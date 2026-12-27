#include "peripheral_core.h"

#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

// Zero static links to setupapi/cfgmgr32/hid/bthprops/BluetoothApis:
// every DLL is loaded on-demand for the duration of a poll and immediately unloaded via FreeLibrary.

DEFINE_GUID(GUID_BLUETOOTH_GATT_SERVICE, 0x6e3bb679, 0x4372, 0x40c8, 0x9e, 0xaa, 0x45, 0x09, 0xdf, 0x26, 0x0c, 0xd8);

#ifndef DEVPKEY_Device_IsPresent_Fixed
DEFINE_DEVPROPKEY(DEVPKEY_Device_IsPresent_Fixed, 0x83da6326, 0x97a6, 0x4088, 0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29, 15);
#endif

#ifndef DEVPKEY_Device_BatteryLevel_Fixed
DEFINE_DEVPROPKEY(DEVPKEY_Device_BatteryLevel_Fixed, 0x104ea319, 0x6ee2, 0x4701, 0xbd, 0x47, 0x8d, 0xdb, 0xf4, 0x25, 0xbb, 0xe5, 2);
#endif

static const BYTE HEADSET_PAYLOAD_64[64] = {
    0x02, 0x00, 0x63, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x80, 0x21, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xc4, 0x00
};

// ===== Dynamic API Table (loaded per poll, freed before returning) =====

struct DeviceApis {
    HMODULE hSetupApi;
    HMODULE hCfgMgr;
    HMODULE hHid;
    HMODULE hBt;

    // setupapi.dll
    HDEVINFO (WINAPI *SetupDiGetClassDevsW)(const GUID*, PCWSTR, HWND, DWORD);
    BOOL (WINAPI *SetupDiEnumDeviceInterfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID*, DWORD, PSP_DEVICE_INTERFACE_DATA);
    BOOL (WINAPI *SetupDiGetDeviceInterfaceDetailW)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_W, DWORD, PDWORD, PSP_DEVINFO_DATA);
    BOOL (WINAPI *SetupDiGetDevicePropertyW)(HDEVINFO, PSP_DEVINFO_DATA, const DEVPROPKEY*, DEVPROPTYPE*, PBYTE, DWORD, PDWORD, DWORD);
    BOOL (WINAPI *SetupDiDestroyDeviceInfoList)(HDEVINFO);

    // cfgmgr32.dll
    CONFIGRET (WINAPI *CM_Locate_DevNodeW)(PDEVINST, DEVINSTID_W, ULONG);
    CONFIGRET (WINAPI *CM_Get_DevNode_PropertyW)(DEVINST, const DEVPROPKEY*, DEVPROPTYPE*, PBYTE, PULONG, ULONG);
    CONFIGRET (WINAPI *CM_Get_DevNode_Status)(PULONG, PULONG, DEVINST, ULONG);
    CONFIGRET (WINAPI *CM_Get_Parent)(PDEVINST, DEVINST, ULONG);

    // hid.dll
    void (WINAPI *HidD_GetHidGuid)(LPGUID);
    BOOLEAN (WINAPI *HidD_GetAttributes)(HANDLE, PHIDD_ATTRIBUTES);
    BOOLEAN (WINAPI *HidD_GetProductString)(HANDLE, PVOID, ULONG);
    BOOLEAN (WINAPI *HidD_GetSerialNumberString)(HANDLE, PVOID, ULONG);
    BOOLEAN (WINAPI *HidD_GetPreparsedData)(HANDLE, PHIDP_PREPARSED_DATA*);
    BOOLEAN (WINAPI *HidD_FreePreparsedData)(PHIDP_PREPARSED_DATA);
    BOOLEAN (WINAPI *HidD_SetFeature)(HANDLE, PVOID, ULONG);
    BOOLEAN (WINAPI *HidD_GetFeature)(HANDLE, PVOID, ULONG);
    BOOLEAN (WINAPI *HidD_GetInputReport)(HANDLE, PVOID, ULONG);
    BOOLEAN (WINAPI *HidD_FlushQueue)(HANDLE);
    BOOLEAN (WINAPI *HidD_SetOutputReport)(HANDLE, PVOID, ULONG);
    NTSTATUS (WINAPI *HidP_GetCaps)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);
    NTSTATUS (WINAPI *HidP_GetValueCaps)(HIDP_REPORT_TYPE, PHIDP_VALUE_CAPS, PUSHORT, PHIDP_PREPARSED_DATA);
    NTSTATUS (WINAPI *HidP_GetUsageValue)(HIDP_REPORT_TYPE, USAGE, USHORT, USAGE, PULONG, PHIDP_PREPARSED_DATA, PCHAR, ULONG);

    // BluetoothAPIs.dll (optional — may be missing on desktops without Bluetooth)
    HRESULT (WINAPI *BluetoothGATTGetCharacteristics)(HANDLE, PBTH_LE_GATT_SERVICE, USHORT, PBTH_LE_GATT_CHARACTERISTIC, PUSHORT, ULONG);
    HRESULT (WINAPI *BluetoothGATTGetCharacteristicValue)(HANDLE, PBTH_LE_GATT_CHARACTERISTIC, ULONG, PBTH_LE_GATT_CHARACTERISTIC_VALUE, PUSHORT, ULONG);

    bool LoadCore() {
        memset(this, 0, sizeof(*this));
        hSetupApi = LoadLibraryW(L"setupapi.dll");
        hCfgMgr   = LoadLibraryW(L"cfgmgr32.dll");
        hHid      = LoadLibraryW(L"hid.dll");
        hBt       = LoadLibraryW(L"BluetoothAPIs.dll");

        if (!hSetupApi || !hCfgMgr || !hHid) {
            Unload();
            return false;
        }

        *(FARPROC*)&SetupDiGetClassDevsW             = GetProcAddress(hSetupApi, "SetupDiGetClassDevsW");
        *(FARPROC*)&SetupDiEnumDeviceInterfaces      = GetProcAddress(hSetupApi, "SetupDiEnumDeviceInterfaces");
        *(FARPROC*)&SetupDiGetDeviceInterfaceDetailW = GetProcAddress(hSetupApi, "SetupDiGetDeviceInterfaceDetailW");
        *(FARPROC*)&SetupDiGetDevicePropertyW        = GetProcAddress(hSetupApi, "SetupDiGetDevicePropertyW");
        *(FARPROC*)&SetupDiDestroyDeviceInfoList     = GetProcAddress(hSetupApi, "SetupDiDestroyDeviceInfoList");

        *(FARPROC*)&CM_Locate_DevNodeW        = GetProcAddress(hCfgMgr, "CM_Locate_DevNodeW");
        *(FARPROC*)&CM_Get_DevNode_PropertyW  = GetProcAddress(hCfgMgr, "CM_Get_DevNode_PropertyW");
        *(FARPROC*)&CM_Get_DevNode_Status     = GetProcAddress(hCfgMgr, "CM_Get_DevNode_Status");
        *(FARPROC*)&CM_Get_Parent             = GetProcAddress(hCfgMgr, "CM_Get_Parent");

        *(FARPROC*)&HidD_GetHidGuid            = GetProcAddress(hHid, "HidD_GetHidGuid");
        *(FARPROC*)&HidD_GetAttributes         = GetProcAddress(hHid, "HidD_GetAttributes");
        *(FARPROC*)&HidD_GetProductString      = GetProcAddress(hHid, "HidD_GetProductString");
        *(FARPROC*)&HidD_GetSerialNumberString = GetProcAddress(hHid, "HidD_GetSerialNumberString");
        *(FARPROC*)&HidD_GetPreparsedData      = GetProcAddress(hHid, "HidD_GetPreparsedData");
        *(FARPROC*)&HidD_FreePreparsedData     = GetProcAddress(hHid, "HidD_FreePreparsedData");
        *(FARPROC*)&HidD_SetFeature            = GetProcAddress(hHid, "HidD_SetFeature");
        *(FARPROC*)&HidD_GetFeature            = GetProcAddress(hHid, "HidD_GetFeature");
        *(FARPROC*)&HidD_GetInputReport        = GetProcAddress(hHid, "HidD_GetInputReport");
        *(FARPROC*)&HidD_FlushQueue            = GetProcAddress(hHid, "HidD_FlushQueue");
        *(FARPROC*)&HidD_SetOutputReport       = GetProcAddress(hHid, "HidD_SetOutputReport");
        *(FARPROC*)&HidP_GetCaps               = GetProcAddress(hHid, "HidP_GetCaps");
        *(FARPROC*)&HidP_GetValueCaps          = GetProcAddress(hHid, "HidP_GetValueCaps");
        *(FARPROC*)&HidP_GetUsageValue         = GetProcAddress(hHid, "HidP_GetUsageValue");

        if (hBt) {
            *(FARPROC*)&BluetoothGATTGetCharacteristics     = GetProcAddress(hBt, "BluetoothGATTGetCharacteristics");
            *(FARPROC*)&BluetoothGATTGetCharacteristicValue = GetProcAddress(hBt, "BluetoothGATTGetCharacteristicValue");
        }

        if (!SetupDiGetClassDevsW || !SetupDiEnumDeviceInterfaces || !SetupDiGetDeviceInterfaceDetailW ||
            !SetupDiGetDevicePropertyW || !SetupDiDestroyDeviceInfoList ||
            !CM_Locate_DevNodeW || !CM_Get_DevNode_PropertyW || !CM_Get_DevNode_Status || !CM_Get_Parent ||
            !HidD_GetHidGuid || !HidD_GetAttributes || !HidD_GetProductString || !HidD_GetSerialNumberString ||
            !HidD_GetPreparsedData || !HidD_FreePreparsedData || !HidD_SetFeature || !HidD_GetFeature ||
            !HidD_GetInputReport || !HidP_GetCaps || !HidP_GetValueCaps || !HidP_GetUsageValue) {
            Unload();
            return false;
        }
        return true;
    }

    void Unload() {
        if (hBt)       { FreeLibrary(hBt);       hBt = NULL; }
        if (hHid)      { FreeLibrary(hHid);      hHid = NULL; }
        if (hCfgMgr)   { FreeLibrary(hCfgMgr);   hCfgMgr = NULL; }
        if (hSetupApi) { FreeLibrary(hSetupApi); hSetupApi = NULL; }
    }
};

static void InitPeripheralDevice(PeripheralDevice* dev) {
    memset(dev, 0, sizeof(PeripheralDevice));
    dev->currentBattery = -1;
    dev->lastBattery = -1;
    dev->chargingState = CHARGING_UNKNOWN;
    InitBatteryStatsTracker(&dev->stats);
    dev->awakeSeconds = 0;
    dev->estimatedRemainingMinutes = -1;
}

static bool IsHeadsetPid(USHORT pid) {
    switch (pid) {
        case 0x0565: case 0x0527: case 0x0555: case 0x0567:
        case 0x0529: case 0x053A: case 0x0546: case 0x0547:
        case 0x0524: case 0x0520: case 0x0521:
            return true;
        default: return false;
    }
}

static bool IsMousePid(USHORT pid) {
    switch (pid) {
        case 0x00B7: case 0x00B6: case 0x00C3: case 0x00A5: case 0x0090:
        case 0x0078: case 0x0083: case 0x00B9: case 0x009C: case 0x00B2:
        case 0x00C0: case 0x007B: case 0x0084: case 0x008F: case 0x00A4:
            return true;
        default: return false;
    }
}

static bool IsKeyboardPid(USHORT pid) {
    switch (pid) {
        case 0x0256: case 0x0282: case 0x0284: case 0x0258: case 0x0296:
        case 0x0252: case 0x026B: case 0x0266: case 0x0286: case 0x02A5:
        case 0x02A6: case 0x02A7: case 0x0245: case 0x026F: case 0x02A2: case 0x026C:
            return true;
        default: return false;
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
        if (wcsstr(lower, L"controller") || wcsstr(lower, L"gamepad") || wcsstr(lower, L"xbox") || wcsstr(lower, L"dualsense") || wcsstr(lower, L"joystick"))
            return DEVICE_TYPE_CONTROLLER;
        if (wcsstr(lower, L"headset") || wcsstr(lower, L"blackshark") || wcsstr(lower, L"barracuda") || wcsstr(lower, L"kraken") || wcsstr(lower, L"nari") || wcsstr(lower, L"headphone") || wcsstr(lower, L"earbuds") || wcsstr(lower, L"airpods") || wcsstr(lower, L"buds"))
            return DEVICE_TYPE_HEADSET;
        if (wcsstr(lower, L"keychron") && (wcsstr(lower, L"mouse") || wcsstr(lower, L"m6") || wcsstr(lower, L"m1") || wcsstr(lower, L"m2") || wcsstr(lower, L"m3") || wcsstr(lower, L"m4") || wcsstr(lower, L"m7")))
            return DEVICE_TYPE_MOUSE;
        if (wcsstr(lower, L"mouse") || wcsstr(lower, L"deathadder") || wcsstr(lower, L"viper") || wcsstr(lower, L"basilisk") || wcsstr(lower, L"naga") || wcsstr(lower, L"cobra") || wcsstr(lower, L"orochi") || wcsstr(lower, L"mamba") || wcsstr(lower, L"m6"))
            return DEVICE_TYPE_MOUSE;
        if (wcsstr(lower, L"keyboard") || wcsstr(lower, L"blackwidow") || wcsstr(lower, L"huntsman") || wcsstr(lower, L"deathstalker") || wcsstr(lower, L"ornata") || wcsstr(lower, L"cynosa") || wcsstr(lower, L"tartarus") || wcsstr(lower, L"keychron"))
            return DEVICE_TYPE_KEYBOARD;
    }

    if (devPath && (wcsstr(devPath, L"col04") || wcsstr(devPath, L"Col04")))
        return DEVICE_TYPE_HEADSET;

    return DEVICE_TYPE_GENERIC;
}

static int QuerySingleBleBattery(const DeviceApis& api, const PeripheralDevice* dev) {
    if (!api.BluetoothGATTGetCharacteristics || !api.BluetoothGATTGetCharacteristicValue) return -1;

    HANDLE hService = CreateFileW(dev->queryPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hService == INVALID_HANDLE_VALUE) return -1;

    int resultBattery = -1;
    USHORT charCount = 0;
    HRESULT hr = api.BluetoothGATTGetCharacteristics(hService, NULL, 0, NULL, &charCount, BLUETOOTH_GATT_FLAG_NONE);
    if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) && charCount > 0) {
        PBTH_LE_GATT_CHARACTERISTIC pChars = (PBTH_LE_GATT_CHARACTERISTIC)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(BTH_LE_GATT_CHARACTERISTIC) * charCount);
        if (pChars) {
            USHORT actualCount = 0;
            hr = api.BluetoothGATTGetCharacteristics(hService, NULL, charCount, pChars, &actualCount, BLUETOOTH_GATT_FLAG_NONE);
            if (SUCCEEDED(hr)) {
                for (USHORT c = 0; c < actualCount; c++) {
                    if (pChars[c].CharacteristicUuid.IsShortUuid && pChars[c].CharacteristicUuid.Value.ShortUuid == 0x2A19) {
                        USHORT valSize = 0;
                        hr = api.BluetoothGATTGetCharacteristicValue(hService, &pChars[c], 0, NULL, &valSize, BLUETOOTH_GATT_FLAG_NONE);
                        if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) && valSize > 0) {
                            PBTH_LE_GATT_CHARACTERISTIC_VALUE pVal = (PBTH_LE_GATT_CHARACTERISTIC_VALUE)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, valSize);
                            if (pVal) {
                                hr = api.BluetoothGATTGetCharacteristicValue(hService, &pChars[c], valSize, pVal, NULL, BLUETOOTH_GATT_FLAG_NONE);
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

static int QuerySingleStandardHidBattery(const DeviceApis& api, const PeripheralDevice* dev) {
    HANDLE hDev = CreateFileW(dev->queryPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hDev == INVALID_HANDLE_VALUE) hDev = CreateFileW(dev->queryPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hDev == INVALID_HANDLE_VALUE) hDev = CreateFileW(dev->queryPath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hDev == INVALID_HANDLE_VALUE) return -1;

    int resultBattery = -1;
    PHIDP_PREPARSED_DATA pPreparsed = NULL;
    if (api.HidD_GetPreparsedData(hDev, &pPreparsed)) {
        HIDP_CAPS caps;
        if (api.HidP_GetCaps(pPreparsed, &caps) == HIDP_STATUS_SUCCESS) {
            if (dev->isFeatureReport && caps.FeatureReportByteLength > 0) {
                BYTE* report = (BYTE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, caps.FeatureReportByteLength);
                if (report) {
                    report[0] = (BYTE)dev->reportId;
                    if (api.HidD_GetFeature(hDev, report, caps.FeatureReportByteLength)) {
                        ULONG val = 0;
                        if (api.HidP_GetUsageValue(HidP_Feature, dev->usagePage, 0, dev->usage, &val, pPreparsed, (PCHAR)report, caps.FeatureReportByteLength) == HIDP_STATUS_SUCCESS) {
                            if (dev->logicalMax > dev->logicalMin && dev->logicalMax != 100) {
                                int scaled = (int)(((val - dev->logicalMin) * 100.0) / (dev->logicalMax - dev->logicalMin) + 0.5);
                                if (scaled >= 0 && scaled <= 100) resultBattery = scaled;
                            } else if (val <= 100) {
                                resultBattery = (int)val;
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
                    if (api.HidD_GetInputReport(hDev, report, caps.InputReportByteLength)) {
                        ULONG val = 0;
                        if (api.HidP_GetUsageValue(HidP_Input, dev->usagePage, 0, dev->usage, &val, pPreparsed, (PCHAR)report, caps.InputReportByteLength) == HIDP_STATUS_SUCCESS) {
                            if (dev->logicalMax > dev->logicalMin && dev->logicalMax != 100) {
                                int scaled = (int)(((val - dev->logicalMin) * 100.0) / (dev->logicalMax - dev->logicalMin) + 0.5);
                                if (scaled >= 0 && scaled <= 100) resultBattery = scaled;
                            } else if (val <= 100) {
                                resultBattery = (int)val;
                            }
                        }
                    }
                    HeapFree(GetProcessHeap(), 0, report);
                }
            }
        }
        api.HidD_FreePreparsedData(pPreparsed);
    }
    CloseHandle(hDev);
    return resultBattery;
}

static void QuerySingleKeychronPower(const DeviceApis& api, const PeripheralDevice* dev, int* outBattery, ChargingState* outCharging) {
    *outBattery = -1;
    *outCharging = CHARGING_UNKNOWN;

    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') paths[pathCount++] = dev->queryPath;
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (hDev == INVALID_HANDLE_VALUE) continue;

        HIDP_CAPS caps = {0};
        bool gotCaps = false;
        PHIDP_PREPARSED_DATA pPrep = NULL;
        if (api.HidD_GetPreparsedData(hDev, &pPrep)) {
            if (api.HidP_GetCaps(pPrep, &caps) == HIDP_STATUS_SUCCESS) {
                gotCaps = true;
            }
            api.HidD_FreePreparsedData(pPrep);
        }

        if (!gotCaps || caps.UsagePage != 0xFFC1 || caps.InputReportByteLength < 21 || caps.OutputReportByteLength < 21) {
            CloseHandle(hDev);
            continue;
        }

        DWORD outLen = caps.OutputReportByteLength;
        DWORD inLen = caps.InputReportByteLength;
        if (outLen > 128 || inLen > 128) {
            CloseHandle(hDev);
            continue;
        }

        for (int attempt = 0; attempt < 3; attempt++) {
            if (attempt > 0) Sleep(80);
            if (api.HidD_FlushQueue) api.HidD_FlushQueue(hDev);

            BYTE outBuf[128] = {0};
            outBuf[0] = 0xB3;
            outBuf[1] = 0x06;

            OVERLAPPED ovWrite = {0};
            ovWrite.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD written = 0;
            BOOL wRes = WriteFile(hDev, outBuf, outLen, &written, &ovWrite);
            if (!wRes && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(ovWrite.hEvent, 300) == WAIT_OBJECT_0) {
                    wRes = GetOverlappedResult(hDev, &ovWrite, &written, FALSE);
                } else {
                    CancelIo(hDev);
                    GetOverlappedResult(hDev, &ovWrite, &written, TRUE);
                    wRes = FALSE;
                }
            }
            if (ovWrite.hEvent) CloseHandle(ovWrite.hEvent);

            if (!wRes && api.HidD_SetOutputReport) {
                wRes = api.HidD_SetOutputReport(hDev, outBuf, outLen);
            }

            if (wRes) {
                ULONGLONG deadline = GetTickCount64() + 500;
                for (;;) {
                    ULONGLONG now = GetTickCount64();
                    if (now >= deadline) break;
                    DWORD left = (DWORD)(deadline - now);

                    BYTE inBuf[128] = {0};
                    OVERLAPPED ovRead = {0};
                    ovRead.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
                    DWORD readBytes = 0;
                    BOOL rRes = ReadFile(hDev, inBuf, inLen, &readBytes, &ovRead);
                    if (!rRes && GetLastError() == ERROR_IO_PENDING) {
                        if (WaitForSingleObject(ovRead.hEvent, left) == WAIT_OBJECT_0) {
                            rRes = GetOverlappedResult(hDev, &ovRead, &readBytes, FALSE);
                        } else {
                            CancelIo(hDev);
                            GetOverlappedResult(hDev, &ovRead, &readBytes, TRUE);
                            rRes = FALSE;
                        }
                    }
                    if (ovRead.hEvent) CloseHandle(ovRead.hEvent);

                    if (!rRes || readBytes == 0) break;

                    BYTE raw = 0;
                    bool matched = false;
                    if (readBytes >= 21 && inBuf[0] == 0xB4 && inBuf[1] == 0x06) {
                        raw = inBuf[20];
                        matched = true;
                    } else if (readBytes >= 22 && inBuf[1] == 0xB4 && inBuf[2] == 0x06) {
                        raw = inBuf[21];
                        matched = true;
                    }

                    if (matched) {
                        int level = (int)(raw & 0x7F);
                        bool charging = (raw & 0x80) != 0;
                        if (level >= 1 && level <= 100) {
                            *outBattery = level;
                            *outCharging = charging ? CHARGING_CHARGING : CHARGING_DISCHARGING;
                            CloseHandle(hDev);
                            return;
                        }
                    }
                }
            }
        }
        CloseHandle(hDev);
    }
}

static void CreateOpenRazerReport(BYTE* buf, BYTE txId, BYTE cmdId) {
    memset(buf, 0, 91);
    buf[0] = 0x00;
    buf[1] = 0x00;
    buf[2] = txId;
    buf[6] = 0x02;
    buf[7] = 0x07;
    buf[8] = cmdId;
    BYTE crc = 0;
    for (int i = 2; i <= 88; i++) crc ^= buf[i];
    buf[89] = crc;
    buf[90] = 0x00;
}

static void QuerySingleOpenRazerPower(const DeviceApis& api, const PeripheralDevice* dev, int* outBattery, ChargingState* outCharging) {
    *outBattery = -1;
    *outCharging = CHARGING_UNKNOWN;
    BYTE txIds[] = { 0x00, 0x1F, 0x3F };

    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') paths[pathCount++] = dev->queryPath;
    for (int c = 0; c < dev->candidatePathCount; c++) {
        if (dev->candidatePaths[c][0] != L'\0' && wcscmp(dev->candidatePaths[c], dev->queryPath) != 0) {
            paths[pathCount++] = dev->candidatePaths[c];
        }
    }

    for (int p = 0; p < pathCount; p++) {
        HANDLE hDev = CreateFileW(paths[p], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hDev == INVALID_HANDLE_VALUE) hDev = CreateFileW(paths[p], 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hDev == INVALID_HANDLE_VALUE) continue;

        for (int t = 0; t < 3; t++) {
            BYTE report[91];
            CreateOpenRazerReport(report, txIds[t], 0x80);
            if (api.HidD_SetFeature(hDev, report, 91)) {
                Sleep(30);
                BYTE res[91] = {0};
                if (api.HidD_GetFeature(hDev, res, 91) && res[1] == 0x02) {
                    int val = res[10] > 0 ? res[10] : res[9];
                    if (val > 0) {
                        *outBattery = (val > 100) ? (int)((val / 255.0) * 100.0 + 0.5) : val;

                        BYTE chargeReport[91];
                        CreateOpenRazerReport(chargeReport, txIds[t], 0x84);
                        if (api.HidD_SetFeature(hDev, chargeReport, 91)) {
                            Sleep(30);
                            BYTE chargeRes[91] = {0};
                            if (api.HidD_GetFeature(hDev, chargeRes, 91) &&
                                chargeRes[1] == 0x02 && chargeRes[7] == 0x07 && chargeRes[8] == 0x84) {
                                BYTE c9 = chargeRes[9], c10 = chargeRes[10];
                                if ((c9 == 0x00 || c9 == 0x01) && (c10 == 0x00 || c10 == 0x01)) {
                                    *outCharging = (c10 == 0x01 || c9 == 0x01) ? CHARGING_CHARGING : CHARGING_DISCHARGING;
                                }
                            }
                        }
                        CloseHandle(hDev);
                        return;
                    }
                }
            }
        }
        CloseHandle(hDev);
    }
}

static int QuerySingleHeadsetBattery(const PeripheralDevice* dev) {
    int pathCount = 0;
    const WCHAR* paths[MAX_CANDIDATE_PATHS + 1];
    if (dev->queryPath[0] != L'\0') paths[pathCount++] = dev->queryPath;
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

            if (rRes && readBytes > 13 && inBuf[13] > 0 && inBuf[13] <= 100) {
                CloseHandle(hDev);
                return (int)inBuf[13];
            }
        }
        CloseHandle(hDev);
    }
    return -1;
}

static void DiscoverBleBatteryDevices(const DeviceApis& api, PeripheralDevice* outDevs, int* outCount, int maxDevs) {
    HDEVINFO hDevInfo = api.SetupDiGetClassDevsW(&GUID_BLUETOOTH_GATT_SERVICE, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

    for (DWORD i = 0; api.SetupDiEnumDeviceInterfaces(hDevInfo, NULL, &GUID_BLUETOOTH_GATT_SERVICE, i, &ifData); i++) {
        BYTE detailBuffer[2048];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W pDetail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)detailBuffer;
        pDetail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devInfoData;
        devInfoData.cbSize = sizeof(SP_DEVINFO_DATA);
        DWORD requiredSize = 0;

        if (api.SetupDiGetDeviceInterfaceDetailW(hDevInfo, &ifData, pDetail, sizeof(detailBuffer), &requiredSize, &devInfoData)) {
            if (!wcsstr(pDetail->DevicePath, L"0000180f") && !wcsstr(pDetail->DevicePath, L"0000180F")) continue;

            DEVPROPTYPE propType;
            GUID containerId = {0};
            api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

            WCHAR contIdStr[64] = {0};
            swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                containerId.Data1, containerId.Data2, containerId.Data3,
                containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

            WCHAR friendlyName[128] = {0};
            WCHAR parentId[512] = {0};
            api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_Parent, &propType, (PBYTE)parentId, sizeof(parentId), NULL, 0);

            DEVPROP_BOOLEAN isPres = DEVPROP_FALSE;
            bool isBleConnected = false;
            int initialBattery = -1;

            if (parentId[0] != L'\0') {
                DEVNODE parentDevNode = 0;
                if (api.CM_Locate_DevNodeW(&parentDevNode, parentId, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
                    DEVPROPTYPE cType;
                    ULONG cSize = sizeof(isPres);
                    if (api.CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_IsPresent_Fixed, &cType, (PBYTE)&isPres, &cSize, 0) == CR_SUCCESS) {
                        if (isPres != DEVPROP_FALSE) isBleConnected = true;
                    }
                    ULONG devStatus = 0, devProb = 0;
                    if (api.CM_Get_DevNode_Status(&devStatus, &devProb, parentDevNode, 0) == CR_SUCCESS) {
                        if (devStatus & 0x02000000) isBleConnected = false;
                        else if (devStatus & 0x00000008) isBleConnected = true;
                    }
                    if (isBleConnected) {
                        BYTE bLevel = 0;
                        ULONG bSize = sizeof(bLevel);
                        if (api.CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_BatteryLevel_Fixed, &cType, (PBYTE)&bLevel, &bSize, 0) == CR_SUCCESS && bLevel <= 100) {
                            initialBattery = (int)bLevel;
                        }
                    }

                    DEVPROPTYPE nameType;
                    ULONG nameSize = sizeof(friendlyName);
                    if (api.CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)friendlyName, &nameSize, 0) != CR_SUCCESS || friendlyName[0] == L'\0') {
                        nameSize = sizeof(friendlyName);
                        api.CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_NAME, &nameType, (PBYTE)friendlyName, &nameSize, 0);
                    }
                    if (friendlyName[0] == L'\0') {
                        nameSize = sizeof(friendlyName);
                        api.CM_Get_DevNode_PropertyW(parentDevNode, &DEVPKEY_Device_DeviceDesc, &nameType, (PBYTE)friendlyName, &nameSize, 0);
                    }
                    if (wcsstr(friendlyName, L"Bluetooth LE") || friendlyName[0] == L'\0') {
                        DEVNODE grandParentDevNode = 0;
                        if (api.CM_Get_Parent(&grandParentDevNode, parentDevNode, 0) == CR_SUCCESS) {
                            WCHAR grandName[128] = {0};
                            ULONG grandSize = sizeof(grandName);
                            if (api.CM_Get_DevNode_PropertyW(grandParentDevNode, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)grandName, &grandSize, 0) == CR_SUCCESS && grandName[0] != L'\0') {
                                wcscpy_s(friendlyName, 128, grandName);
                            } else {
                                grandSize = sizeof(grandName);
                                if (api.CM_Get_DevNode_PropertyW(grandParentDevNode, &DEVPKEY_NAME, &nameType, (PBYTE)grandName, &grandSize, 0) == CR_SUCCESS && grandName[0] != L'\0') {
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
                if (!api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)friendlyName, sizeof(friendlyName), &nameSize, 0) || friendlyName[0] == L'\0') {
                    api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_NAME, &nameType, (PBYTE)friendlyName, sizeof(friendlyName), &nameSize, 0);
                }
            }
            if (friendlyName[0] == L'\0') wcscpy_s(friendlyName, 128, L"Bluetooth LE Device");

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
                if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) { devIdx = d; break; }
                if (wcscmp(outDevs[d].persistentId, persistentId) == 0) { devIdx = d; break; }
            }

            if (devIdx < 0 && *outCount < maxDevs) {
                devIdx = (*outCount)++;
                InitPeripheralDevice(&outDevs[devIdx]);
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
    api.SetupDiDestroyDeviceInfoList(hDevInfo);
}

static void DiscoverAllPeripheralsInternal(const DeviceApis& api, PeripheralDevice* outDevs, int* outCount, int maxDevs) {
    GUID hidGuid;
    api.HidD_GetHidGuid(&hidGuid);

    HDEVINFO hDevInfo = api.SetupDiGetClassDevsW(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) {
        *outCount = 0;
        return;
    }

    SP_DEVICE_INTERFACE_DATA ifData;
    ifData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);
    int count = 0;

    for (DWORD i = 0; api.SetupDiEnumDeviceInterfaces(hDevInfo, NULL, &hidGuid, i, &ifData); i++) {
        BYTE detailBuffer[2048];
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W pDetail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)detailBuffer;
        pDetail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devInfoData;
        devInfoData.cbSize = sizeof(SP_DEVINFO_DATA);
        DWORD requiredSize = 0;

        if (api.SetupDiGetDeviceInterfaceDetailW(hDevInfo, &ifData, pDetail, sizeof(detailBuffer), &requiredSize, &devInfoData)) {
            HANDLE hDev = CreateFileW(pDetail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev == INVALID_HANDLE_VALUE) hDev = CreateFileW(pDetail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev == INVALID_HANDLE_VALUE) hDev = CreateFileW(pDetail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (hDev != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attr;
                attr.Size = sizeof(HIDD_ATTRIBUTES);
                if (api.HidD_GetAttributes(hDev, &attr)) {
                    if (attr.VendorID == RAZER_VID) {
                        DEVPROPTYPE propType;
                        GUID containerId = {0};
                        api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                        WCHAR contIdStr[64] = {0};
                        swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                            containerId.Data1, containerId.Data2, containerId.Data3,
                            containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                            containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                        WCHAR parentId[512] = {0};
                        api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_Parent, &propType, (PBYTE)parentId, sizeof(parentId), NULL, 0);

                        WCHAR prodString[256] = {0}, serialString[256] = {0};
                        api.HidD_GetProductString(hDev, prodString, sizeof(prodString));
                        api.HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));

                        bool hasValidSerial = false;
                        if (wcslen(serialString) > 3) {
                            for (size_t s = 0; s < wcslen(serialString); s++) if (serialString[s] != L'0') { hasValidSerial = true; break; }
                        }

                        WCHAR usbInstance[128] = {0};
                        const WCHAR* pSlash = wcsrchr(parentId, L'\\');
                        if (pSlash) {
                            wcsncpy_s(usbInstance, 128, pSlash + 1, _TRUNCATE);
                            WCHAR* pAmp = wcsrchr(usbInstance, L'&');
                            if (pAmp && (pAmp - usbInstance > 4)) *pAmp = L'\0';
                        }

                        WCHAR persistentId[128] = {0};
                        if (hasValidSerial) swprintf_s(persistentId, 128, L"SN_%s", serialString);
                        else if (usbInstance[0] != L'\0') {
                            for (int c = 0; usbInstance[c] != L'\0'; c++) if (usbInstance[c] == L'&' || usbInstance[c] == L'#') usbInstance[c] = L'_';
                            swprintf_s(persistentId, 128, L"VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, usbInstance);
                        } else swprintf_s(persistentId, 128, L"VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);

                        int devIdx = -1;
                        for (int d = 0; d < count; d++) {
                            if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) { devIdx = d; break; }
                            if (wcscmp(outDevs[d].persistentId, persistentId) == 0) { devIdx = d; break; }
                        }

                        if (devIdx < 0 && count < maxDevs) {
                            devIdx = count++;
                            InitPeripheralDevice(&outDevs[devIdx]);
                            wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                            wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                            outDevs[devIdx].vendorId = attr.VendorID;
                            outDevs[devIdx].productId = attr.ProductID;
                            outDevs[devIdx].protocol = PROTOCOL_RAZER;
                            outDevs[devIdx].isConnected = true;

                            if (prodString[0] != L'\0') wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                            else if (IsHeadsetPid(attr.ProductID)) swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Headset (0x%04X)", attr.ProductID);
                            else if (IsKeyboardPid(attr.ProductID)) swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Keyboard (0x%04X)", attr.ProductID);
                            else swprintf_s(outDevs[devIdx].defaultName, 128, L"Razer Mouse (0x%04X)", attr.ProductID);

                            outDevs[devIdx].type = ClassifyDevice(attr.ProductID, prodString, pDetail->DevicePath);
                        }

                        if (devIdx >= 0) {
                            outDevs[devIdx].protocol = PROTOCOL_RAZER;
                            if (outDevs[devIdx].candidatePathCount < MAX_CANDIDATE_PATHS) {
                                wcsncpy_s(outDevs[devIdx].candidatePaths[outDevs[devIdx].candidatePathCount++], 512, pDetail->DevicePath, _TRUNCATE);
                            }
                            if (outDevs[devIdx].type == DEVICE_TYPE_HEADSET) {
                                if (wcsstr(pDetail->DevicePath, L"col04") || wcsstr(pDetail->DevicePath, L"Col04") || outDevs[devIdx].queryPath[0] == L'\0')
                                    wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                            } else {
                                if (wcsstr(pDetail->DevicePath, L"MI_00") || wcsstr(pDetail->DevicePath, L"mi_00") || outDevs[devIdx].queryPath[0] == L'\0')
                                    wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                            }
                        }
                    } else if (attr.VendorID == KEYCHRON_VID) {
                        DEVPROPTYPE propType;
                        GUID containerId = {0};
                        api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                        WCHAR contIdStr[64] = {0};
                        swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                            containerId.Data1, containerId.Data2, containerId.Data3,
                            containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                            containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                        WCHAR prodString[256] = {0}, serialString[256] = {0};
                        api.HidD_GetProductString(hDev, prodString, sizeof(prodString));
                        api.HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));

                        WCHAR persistentId[128] = {0};
                        if (wcslen(serialString) > 3) swprintf_s(persistentId, 128, L"SN_%s", serialString);
                        else if (wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) swprintf_s(persistentId, 128, L"KEYCHRON_VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);
                        else swprintf_s(persistentId, 128, L"KEYCHRON_VID_%04X_PID_%04X", attr.VendorID, attr.ProductID);

                        int devIdx = -1;
                        for (int d = 0; d < count; d++) {
                            if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) { devIdx = d; break; }
                            if (wcscmp(outDevs[d].persistentId, persistentId) == 0) { devIdx = d; break; }
                        }

                        if (devIdx < 0 && count < maxDevs) {
                            devIdx = count++;
                            InitPeripheralDevice(&outDevs[devIdx]);
                            wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                            wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                            outDevs[devIdx].vendorId = attr.VendorID;
                            outDevs[devIdx].productId = attr.ProductID;
                            outDevs[devIdx].protocol = PROTOCOL_KEYCHRON;
                            outDevs[devIdx].isConnected = true;

                            if (attr.ProductID == KEYCHRON_M6_DONGLE_PID) wcsncpy_s(outDevs[devIdx].defaultName, 128, L"Keychron M6", _TRUNCATE);
                            else if (prodString[0] != L'\0') wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                            else swprintf_s(outDevs[devIdx].defaultName, 128, L"Keychron Mouse (0x%04X)", attr.ProductID);

                            outDevs[devIdx].type = ClassifyDevice(attr.ProductID, outDevs[devIdx].defaultName, pDetail->DevicePath);
                        }

                        if (devIdx >= 0) {
                            outDevs[devIdx].protocol = PROTOCOL_KEYCHRON;
                            bool isStatusInterface = false;
                            PHIDP_PREPARSED_DATA pPrep = NULL;
                            if (api.HidD_GetPreparsedData(hDev, &pPrep)) {
                                HIDP_CAPS caps;
                                if (api.HidP_GetCaps(pPrep, &caps) == HIDP_STATUS_SUCCESS && caps.UsagePage == 0xFFC1) {
                                    isStatusInterface = true;
                                }
                                api.HidD_FreePreparsedData(pPrep);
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
                        PHIDP_PREPARSED_DATA pPreparsed = NULL;
                        if (api.HidD_GetPreparsedData(hDev, &pPreparsed)) {
                            HIDP_CAPS caps;
                            if (api.HidP_GetCaps(pPreparsed, &caps) == HIDP_STATUS_SUCCESS) {
                                bool foundBattery = false, isFeature = false;
                                USHORT uPage = 0, uUsage = 0;
                                UCHAR repId = 0;
                                LONG lMin = 0, lMax = 100;

                                if (caps.NumberFeatureValueCaps > 0) {
                                    USHORT numCaps = caps.NumberFeatureValueCaps;
                                    PHIDP_VALUE_CAPS valCaps = (PHIDP_VALUE_CAPS)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HIDP_VALUE_CAPS) * numCaps);
                                    if (valCaps) {
                                        if (api.HidP_GetValueCaps(HidP_Feature, valCaps, &numCaps, pPreparsed) == HIDP_STATUS_SUCCESS) {
                                            for (USHORT v = 0; v < numCaps; v++) {
                                                if (valCaps[v].UsagePage == 0x84 || valCaps[v].UsagePage == 0x85 ||
                                                   (valCaps[v].UsagePage == 0x0C && (valCaps[v].NotRange.Usage == 0x83 || valCaps[v].NotRange.Usage == 0x44 || valCaps[v].NotRange.Usage == 0x84))) {
                                                    foundBattery = true; isFeature = true;
                                                    uPage = valCaps[v].UsagePage; uUsage = valCaps[v].NotRange.Usage;
                                                    repId = valCaps[v].ReportID; lMin = valCaps[v].LogicalMin; lMax = valCaps[v].LogicalMax;
                                                    break;
                                                }
                                            }
                                        }
                                        HeapFree(GetProcessHeap(), 0, valCaps);
                                    }
                                }
                                if (!foundBattery && caps.NumberInputValueCaps > 0) {
                                    USHORT numCaps = caps.NumberInputValueCaps;
                                    PHIDP_VALUE_CAPS valCaps = (PHIDP_VALUE_CAPS)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HIDP_VALUE_CAPS) * numCaps);
                                    if (valCaps) {
                                        if (api.HidP_GetValueCaps(HidP_Input, valCaps, &numCaps, pPreparsed) == HIDP_STATUS_SUCCESS) {
                                            for (USHORT v = 0; v < numCaps; v++) {
                                                if (valCaps[v].UsagePage == 0x84 || valCaps[v].UsagePage == 0x85 ||
                                                   (valCaps[v].UsagePage == 0x0C && (valCaps[v].NotRange.Usage == 0x83 || valCaps[v].NotRange.Usage == 0x44 || valCaps[v].NotRange.Usage == 0x84))) {
                                                    foundBattery = true; isFeature = false;
                                                    uPage = valCaps[v].UsagePage; uUsage = valCaps[v].NotRange.Usage;
                                                    repId = valCaps[v].ReportID; lMin = valCaps[v].LogicalMin; lMax = valCaps[v].LogicalMax;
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
                                    api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_ContainerId, &propType, (PBYTE)&containerId, sizeof(containerId), NULL, 0);

                                    WCHAR contIdStr[64] = {0};
                                    swprintf_s(contIdStr, 64, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
                                        containerId.Data1, containerId.Data2, containerId.Data3,
                                        containerId.Data4[0], containerId.Data4[1], containerId.Data4[2], containerId.Data4[3],
                                        containerId.Data4[4], containerId.Data4[5], containerId.Data4[6], containerId.Data4[7]);

                                    WCHAR prodString[256] = {0}, serialString[256] = {0};
                                    api.HidD_GetProductString(hDev, prodString, sizeof(prodString));
                                    api.HidD_GetSerialNumberString(hDev, serialString, sizeof(serialString));
                                    if (prodString[0] == L'\0') {
                                        DEVPROPTYPE nameType;
                                        DWORD nameSize = sizeof(prodString);
                                        if (!api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_FriendlyName, &nameType, (PBYTE)prodString, sizeof(prodString), &nameSize, 0) || prodString[0] == L'\0') {
                                            api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_NAME, &nameType, (PBYTE)prodString, sizeof(prodString), &nameSize, 0);
                                        }
                                    }

                                    bool hasValidSerial = false;
                                    if (wcslen(serialString) > 3) {
                                        for (size_t s = 0; s < wcslen(serialString); s++) if (serialString[s] != L'0') { hasValidSerial = true; break; }
                                    }
                                    WCHAR persistentId[128] = {0};
                                    if (hasValidSerial) swprintf_s(persistentId, 128, L"SN_%s", serialString);
                                    else if (wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) swprintf_s(persistentId, 128, L"HID_VID_%04X_PID_%04X_%s", attr.VendorID, attr.ProductID, contIdStr);
                                    else swprintf_s(persistentId, 128, L"HID_VID_%04X_PID_%04X_%lu", attr.VendorID, attr.ProductID, i);

                                    int devIdx = -1;
                                    for (int d = 0; d < count; d++) {
                                        if (wcscmp(outDevs[d].containerId, contIdStr) == 0 && wcscmp(contIdStr, L"{00000000-0000-0000-0000-000000000000}") != 0) { devIdx = d; break; }
                                        if (wcscmp(outDevs[d].persistentId, persistentId) == 0) { devIdx = d; break; }
                                    }

                                    if (devIdx < 0 && count < maxDevs) {
                                        devIdx = count++;
                                        InitPeripheralDevice(&outDevs[devIdx]);
                                        wcsncpy_s(outDevs[devIdx].persistentId, 128, persistentId, _TRUNCATE);
                                        wcsncpy_s(outDevs[devIdx].containerId, 64, contIdStr, _TRUNCATE);
                                        outDevs[devIdx].vendorId = attr.VendorID;
                                        outDevs[devIdx].productId = attr.ProductID;
                                        outDevs[devIdx].protocol = PROTOCOL_STANDARD_HID;
                                        DEVPROP_BOOLEAN isHidConn = DEVPROP_TRUE;
                                        DEVPROPTYPE hPropType;
                                        if (api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_IsPresent_Fixed, &hPropType, (PBYTE)&isHidConn, sizeof(isHidConn), NULL, 0))
                                            outDevs[devIdx].isConnected = (isHidConn != DEVPROP_FALSE);
                                        else outDevs[devIdx].isConnected = true;
                                        outDevs[devIdx].usagePage = uPage; outDevs[devIdx].usage = uUsage;
                                        outDevs[devIdx].reportId = repId; outDevs[devIdx].logicalMin = lMin;
                                        outDevs[devIdx].logicalMax = lMax; outDevs[devIdx].isFeatureReport = isFeature;
                                        if (prodString[0] != L'\0') wcsncpy_s(outDevs[devIdx].defaultName, 128, prodString, _TRUNCATE);
                                        else swprintf_s(outDevs[devIdx].defaultName, 128, L"HID Device (0x%04X:0x%04X)", attr.VendorID, attr.ProductID);
                                        outDevs[devIdx].type = ClassifyDevice(attr.ProductID, outDevs[devIdx].defaultName, pDetail->DevicePath);
                                        wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                    } else if (devIdx >= 0) {
                                        outDevs[devIdx].protocol = PROTOCOL_STANDARD_HID;
                                        outDevs[devIdx].usagePage = uPage; outDevs[devIdx].usage = uUsage;
                                        outDevs[devIdx].reportId = repId; outDevs[devIdx].logicalMin = lMin;
                                        outDevs[devIdx].logicalMax = lMax; outDevs[devIdx].isFeatureReport = isFeature;
                                        DEVPROP_BOOLEAN isHidConn = DEVPROP_TRUE;
                                        DEVPROPTYPE hPropType;
                                        if (api.SetupDiGetDevicePropertyW(hDevInfo, &devInfoData, &DEVPKEY_Device_IsPresent_Fixed, &hPropType, (PBYTE)&isHidConn, sizeof(isHidConn), NULL, 0))
                                            outDevs[devIdx].isConnected = (isHidConn != DEVPROP_FALSE);
                                        else outDevs[devIdx].isConnected = true;
                                        wcsncpy_s(outDevs[devIdx].queryPath, 512, pDetail->DevicePath, _TRUNCATE);
                                    }
                                }
                            }
                            api.HidD_FreePreparsedData(pPreparsed);
                        }
                    }
                }
                CloseHandle(hDev);
            }
        }
    }
    api.SetupDiDestroyDeviceInfoList(hDevInfo);

    DiscoverBleBatteryDevices(api, outDevs, &count, maxDevs);
    *outCount = count;
}

void DiscoverAllPeripherals(PeripheralDevice* outDevs, int* outCount, int maxDevs) {
    *outCount = 0;
    DeviceApis api;
    if (!api.LoadCore()) return;
    DiscoverAllPeripheralsInternal(api, outDevs, outCount, maxDevs);
    api.Unload();
}

void PollAllPeripherals(PeripheralDevice* tracked, int* trackedCount, int maxDevs) {
    DeviceApis api;
    if (!api.LoadCore()) return;

    PeripheralDevice detected[MAX_TRACKED_DEVICES];
    int detectedCount = 0;
    DiscoverAllPeripheralsInternal(api, detected, &detectedCount, MAX_TRACKED_DEVICES);

    for (int i = 0; i < detectedCount; i++) {
        detected[i].chargingState = CHARGING_UNKNOWN;
        if (detected[i].protocol == PROTOCOL_BLE_GATT) {
            if (detected[i].isConnected) {
                int bat = QuerySingleBleBattery(api, &detected[i]);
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
            int bat = QuerySingleStandardHidBattery(api, &detected[i]);
            if (bat >= 0) {
                detected[i].currentBattery = bat;
                detected[i].lastBattery = bat;
                detected[i].isCached = false;
            }
        } else if (detected[i].protocol == PROTOCOL_KEYCHRON) {
            int bat = -1;
            ChargingState chg = CHARGING_UNKNOWN;
            QuerySingleKeychronPower(api, &detected[i], &bat, &chg);
            if (bat >= 0) {
                detected[i].currentBattery = bat;
                detected[i].lastBattery = bat;
                detected[i].chargingState = chg;
                detected[i].isCached = false;
            }
        } else {
            if (detected[i].type == DEVICE_TYPE_MOUSE || detected[i].type == DEVICE_TYPE_UNKNOWN) {
                int bat = -1;
                ChargingState chg = CHARGING_UNKNOWN;
                QuerySingleOpenRazerPower(api, &detected[i], &bat, &chg);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].chargingState = chg;
                    detected[i].isCached = false;
                    if (detected[i].type == DEVICE_TYPE_UNKNOWN) detected[i].type = DEVICE_TYPE_MOUSE;
                }
            }
            if (detected[i].type == DEVICE_TYPE_KEYBOARD && detected[i].currentBattery < 0) {
                int bat = -1;
                ChargingState chg = CHARGING_UNKNOWN;
                QuerySingleOpenRazerPower(api, &detected[i], &bat, &chg);
                if (bat >= 0) {
                    detected[i].currentBattery = bat;
                    detected[i].lastBattery = bat;
                    detected[i].chargingState = chg;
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

    api.Unload();

    int count = *trackedCount;
    for (int g = 0; g < count; g++) tracked[g].isConnected = false;

    for (int d = 0; d < detectedCount; d++) {
        int matchIdx = -1;
        for (int g = 0; g < count; g++) {
            if (wcscmp(tracked[g].persistentId, detected[d].persistentId) == 0) { matchIdx = g; break; }
        }
        if (matchIdx < 0 && wcscmp(detected[d].containerId, L"{00000000-0000-0000-0000-000000000000}") != 0) {
            for (int g = 0; g < count; g++) {
                if (wcscmp(tracked[g].containerId, detected[d].containerId) == 0) { matchIdx = g; break; }
            }
        }
        if (matchIdx < 0 && detected[d].productId != 0) {
            int pidCountGlobal = 0, pidGlobalIdx = -1;
            for (int g = 0; g < count; g++) if (tracked[g].productId == detected[d].productId) { pidCountGlobal++; pidGlobalIdx = g; }
            int pidCountDetected = 0;
            for (int k = 0; k < detectedCount; k++) if (detected[k].productId == detected[d].productId) pidCountDetected++;
            if (pidCountGlobal == 1 && pidCountDetected == 1) matchIdx = pidGlobalIdx;
        }

        if (matchIdx >= 0) {
            wcsncpy_s(tracked[matchIdx].containerId, 64, detected[d].containerId, _TRUNCATE);
            wcsncpy_s(tracked[matchIdx].defaultName, 128, detected[d].defaultName, _TRUNCATE);
            wcsncpy_s(tracked[matchIdx].queryPath, 512, detected[d].queryPath, _TRUNCATE);
            tracked[matchIdx].candidatePathCount = detected[d].candidatePathCount;
            for (int c = 0; c < detected[d].candidatePathCount; c++) {
                wcsncpy_s(tracked[matchIdx].candidatePaths[c], 512, detected[d].candidatePaths[c], _TRUNCATE);
            }
            if (detected[d].vendorId != 0) tracked[matchIdx].vendorId = detected[d].vendorId;
            tracked[matchIdx].type = detected[d].type;
            tracked[matchIdx].protocol = detected[d].protocol;
            tracked[matchIdx].usagePage = detected[d].usagePage;
            tracked[matchIdx].usage = detected[d].usage;
            tracked[matchIdx].reportId = detected[d].reportId;
            tracked[matchIdx].logicalMin = detected[d].logicalMin;
            tracked[matchIdx].logicalMax = detected[d].logicalMax;
            tracked[matchIdx].isFeatureReport = detected[d].isFeatureReport;
            tracked[matchIdx].isConnected = detected[d].isConnected;

            if (detected[d].isConnected) {
                if (detected[d].currentBattery >= 0) {
                    tracked[matchIdx].currentBattery = detected[d].currentBattery;
                    tracked[matchIdx].lastBattery = detected[d].currentBattery;
                    tracked[matchIdx].chargingState = detected[d].chargingState;
                    tracked[matchIdx].isCached = false;
                } else {
                    tracked[matchIdx].chargingState = CHARGING_UNKNOWN;
                    if (tracked[matchIdx].lastBattery > 0) {
                        tracked[matchIdx].currentBattery = tracked[matchIdx].lastBattery;
                        tracked[matchIdx].isCached = true;
                    } else {
                        tracked[matchIdx].currentBattery = -1;
                        tracked[matchIdx].isCached = false;
                    }
                }
            } else {
                tracked[matchIdx].currentBattery = -1;
                tracked[matchIdx].chargingState = CHARGING_UNKNOWN;
                tracked[matchIdx].isCached = false;
            }
        } else if (count < maxDevs) {
            int newIdx = count++;
            memcpy(&tracked[newIdx], &detected[d], sizeof(PeripheralDevice));
            tracked[newIdx].isConnected = detected[d].isConnected;
            if (!detected[d].isConnected) {
                tracked[newIdx].currentBattery = -1;
                tracked[newIdx].chargingState = CHARGING_UNKNOWN;
                tracked[newIdx].isCached = false;
            } else if (detected[d].currentBattery < 0 && tracked[newIdx].lastBattery > 0) {
                tracked[newIdx].currentBattery = tracked[newIdx].lastBattery;
                tracked[newIdx].chargingState = CHARGING_UNKNOWN;
                tracked[newIdx].isCached = true;
            }
        }
    }

    for (int g = 0; g < count; g++) {
        if (!tracked[g].isConnected) {
            tracked[g].currentBattery = -1;
            tracked[g].chargingState = CHARGING_UNKNOWN;
            tracked[g].isCached = false;
        }
    }

    *trackedCount = count;
}

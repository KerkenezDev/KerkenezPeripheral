#include "peripheral_cli_installer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

// Minimal WinHTTP & CNG definitions for zero-idle dynamic loading (LoadLibrary/FreeLibrary)
typedef LPVOID HINTERNET;
typedef USHORT INTERNET_PORT;
typedef LONG NTSTATUS;

#define WINHTTP_ACCESS_TYPE_DEFAULT_PROXY 0
#define WINHTTP_FLAG_SECURE               0x00800000
#define WINHTTP_QUERY_STATUS_CODE         19
#define WINHTTP_QUERY_FLAG_NUMBER         0x20000000
#define WINHTTP_OPTION_REDIRECT_POLICY    88
#define WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS 2
#define WINHTTP_NO_PROXY_NAME             NULL
#define WINHTTP_NO_PROXY_BYPASS           NULL
#define WINHTTP_NO_REFERER                NULL
#define WINHTTP_DEFAULT_ACCEPT_TYPES      NULL
#define WINHTTP_NO_ADDITIONAL_HEADERS     NULL
#define WINHTTP_NO_REQUEST_DATA           NULL
#define ICU_ESCAPE                        0x80000000

struct KpUrlComponents {
    DWORD dwStructSize;
    LPWSTR lpszScheme;
    DWORD dwSchemeLength;
    int nScheme;
    LPWSTR lpszHostName;
    DWORD dwHostNameLength;
    INTERNET_PORT nPort;
    LPWSTR lpszUserName;
    DWORD dwUserNameLength;
    LPWSTR lpszPassword;
    DWORD dwPasswordLength;
    LPWSTR lpszUrlPath;
    DWORD dwUrlPathLength;
    LPWSTR lpszExtraInfo;
    DWORD dwExtraInfoLength;
};

#define BCRYPT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#define BCRYPT_SHA256_ALGORITHM L"SHA256"

typedef HINTERNET (WINAPI *PFN_WinHttpOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef HINTERNET (WINAPI *PFN_WinHttpConnect)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
typedef HINTERNET (WINAPI *PFN_WinHttpOpenRequest)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR*, DWORD);
typedef BOOL (WINAPI *PFN_WinHttpSendRequest)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *PFN_WinHttpReceiveResponse)(HINTERNET, LPVOID);
typedef BOOL (WINAPI *PFN_WinHttpQueryHeaders)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_WinHttpQueryDataAvailable)(HINTERNET, LPDWORD);
typedef BOOL (WINAPI *PFN_WinHttpReadData)(HINTERNET, LPVOID, DWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_WinHttpCloseHandle)(HINTERNET);
typedef BOOL (WINAPI *PFN_WinHttpCrackUrl)(LPCWSTR, DWORD, DWORD, KpUrlComponents*);
typedef BOOL (WINAPI *PFN_WinHttpSetOption)(HINTERNET, DWORD, LPVOID, DWORD);

typedef NTSTATUS (WINAPI *PFN_BCryptOpenAlgorithmProvider)(LPVOID*, LPCWSTR, LPCWSTR, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptCloseAlgorithmProvider)(LPVOID, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptCreateHash)(LPVOID, LPVOID*, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptHashData)(LPVOID, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptFinishHash)(LPVOID, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptDestroyHash)(LPVOID);

CliInstallState GetCliInstallState(WCHAR* outInstalledVer, DWORD verMaxLen) {
    if (outInstalledVer && verMaxLen > 0) outInstalledVer[0] = L'\0';

    WCHAR exePath[MAX_PATH] = {0};
    if (!GetSuiteCliExePath(exePath, MAX_PATH)) {
        return CLI_NOT_INSTALLED;
    }

    DWORD attr = GetFileAttributesW(exePath);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return CLI_NOT_INSTALLED;
    }

    WCHAR regVer[64] = {0};
    if (ReadInstalledCliVersion(regVer, 64)) {
        if (outInstalledVer && verMaxLen > 0) {
            wcsncpy_s(outInstalledVer, verMaxLen, regVer, _TRUNCATE);
        }
        if (_wcsicmp(regVer, APP_VERSION_W) == 0) {
            return CLI_INSTALLED;
        }
    }
    return CLI_UPDATE_AVAILABLE;
}

static bool IsValidHex64(const char* s) {
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

static bool ParseExpectedSha256Manifest(const std::string& content, const char* expectedFileName, char outHex[65]) {
    outHex[0] = '\0';
    size_t pos = 0;
    while (pos < content.size()) {
        size_t end = content.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = content.size();
        std::string line = content.substr(pos, end - pos);
        pos = end + 1;

        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        size_t sp = line.find_first_of(" \t");
        std::string hash = (sp == std::string::npos) ? line : line.substr(0, sp);
        if (!IsValidHex64(hash.c_str())) continue;

        if (sp == std::string::npos) {
            for (int i = 0; i < 64; i++) outHex[i] = (char)tolower((unsigned char)hash[i]);
            outHex[64] = '\0';
            return true;
        }

        std::string name = line.substr(sp + 1);
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t' || name.front() == '*')) name.erase(name.begin());
        if (name.size() > 2 && name[0] == '.' && (name[1] == '/' || name[1] == '\\')) {
            name = name.substr(2);
        }
        if (_stricmp(name.c_str(), expectedFileName) == 0) {
            for (int i = 0; i < 64; i++) outHex[i] = (char)tolower((unsigned char)hash[i]);
            outHex[64] = '\0';
            return true;
        }
    }
    return false;
}

static bool EnsureSuiteBinOnUserPath(const WCHAR* binDir) {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ | KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = REG_EXPAND_SZ;
    DWORD neededBytes = 0;
    LSTATUS st = RegQueryValueExW(hKey, L"Path", NULL, &type, NULL, &neededBytes);
    std::wstring current;
    if (st == ERROR_SUCCESS && neededBytes > 0) {
        current.resize(neededBytes / sizeof(WCHAR) + 2, L'\0');
        DWORD readBytes = (DWORD)(current.size() * sizeof(WCHAR));
        if (RegQueryValueExW(hKey, L"Path", NULL, &type, (LPBYTE)&current[0], &readBytes) == ERROR_SUCCESS) {
            current.resize(wcslen(current.c_str()));
        } else {
            current.clear();
        }
    }

    // Check case-insensitive presence as a full semicolon-delimited segment
    bool found = false;
    size_t start = 0;
    while (start <= current.size()) {
        size_t semi = current.find(L';', start);
        std::wstring seg = (semi == std::wstring::npos) ? current.substr(start) : current.substr(start, semi - start);
        while (!seg.empty() && (seg.front() == L' ' || seg.front() == L'\t')) seg.erase(seg.begin());
        while (!seg.empty() && (seg.back() == L' ' || seg.back() == L'\t' || seg.back() == L'\\' || seg.back() == L'/')) seg.pop_back();
        if (_wcsicmp(seg.c_str(), binDir) == 0) {
            found = true;
            break;
        }
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }

    if (!found) {
        if (!current.empty() && current.back() != L';') current.push_back(L';');
        current += binDir;
        DWORD writeType = (type == REG_SZ || type == REG_EXPAND_SZ) ? type : REG_EXPAND_SZ;
        RegSetValueExW(hKey, L"Path", 0, writeType, (const BYTE*)current.c_str(),
            (DWORD)((current.size() + 1) * sizeof(WCHAR)));
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 1000, &res);
    }

    RegCloseKey(hKey);
    return true;
}

static bool EnsureDirRecursiveW(const WCHAR* path) {
    WCHAR tmp[MAX_PATH];
    wcsncpy_s(tmp, MAX_PATH, path, _TRUNCATE);
    size_t len = wcslen(tmp);
    for (size_t i = 0; i < len; i++) {
        if ((tmp[i] == L'\\' || tmp[i] == L'/') && i > 2) {
            WCHAR ch = tmp[i];
            tmp[i] = L'\0';
            CreateDirectoryW(tmp, NULL);
            tmp[i] = ch;
        }
    }
    return CreateDirectoryW(tmp, NULL) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

struct WinHttpApi {
    HMODULE mod;
    PFN_WinHttpOpen Open;
    PFN_WinHttpConnect Connect;
    PFN_WinHttpOpenRequest OpenRequest;
    PFN_WinHttpSendRequest SendRequest;
    PFN_WinHttpReceiveResponse ReceiveResponse;
    PFN_WinHttpQueryHeaders QueryHeaders;
    PFN_WinHttpQueryDataAvailable QueryDataAvailable;
    PFN_WinHttpReadData ReadData;
    PFN_WinHttpCloseHandle CloseHandleFn;
    PFN_WinHttpCrackUrl CrackUrl;
    PFN_WinHttpSetOption SetOption;
};

static bool LoadWinHttp(WinHttpApi* api) {
    memset(api, 0, sizeof(*api));
    api->mod = LoadLibraryW(L"winhttp.dll");
    if (!api->mod) return false;
    api->Open = (PFN_WinHttpOpen)GetProcAddress(api->mod, "WinHttpOpen");
    api->Connect = (PFN_WinHttpConnect)GetProcAddress(api->mod, "WinHttpConnect");
    api->OpenRequest = (PFN_WinHttpOpenRequest)GetProcAddress(api->mod, "WinHttpOpenRequest");
    api->SendRequest = (PFN_WinHttpSendRequest)GetProcAddress(api->mod, "WinHttpSendRequest");
    api->ReceiveResponse = (PFN_WinHttpReceiveResponse)GetProcAddress(api->mod, "WinHttpReceiveResponse");
    api->QueryHeaders = (PFN_WinHttpQueryHeaders)GetProcAddress(api->mod, "WinHttpQueryHeaders");
    api->QueryDataAvailable = (PFN_WinHttpQueryDataAvailable)GetProcAddress(api->mod, "WinHttpQueryDataAvailable");
    api->ReadData = (PFN_WinHttpReadData)GetProcAddress(api->mod, "WinHttpReadData");
    api->CloseHandleFn = (PFN_WinHttpCloseHandle)GetProcAddress(api->mod, "WinHttpCloseHandle");
    api->CrackUrl = (PFN_WinHttpCrackUrl)GetProcAddress(api->mod, "WinHttpCrackUrl");
    api->SetOption = (PFN_WinHttpSetOption)GetProcAddress(api->mod, "WinHttpSetOption");
    if (!api->Open || !api->Connect || !api->OpenRequest || !api->SendRequest ||
        !api->ReceiveResponse || !api->QueryHeaders || !api->QueryDataAvailable ||
        !api->ReadData || !api->CloseHandleFn || !api->CrackUrl || !api->SetOption) {
        FreeLibrary(api->mod);
        memset(api, 0, sizeof(*api));
        return false;
    }
    return true;
}

static bool HttpDownloadToBufferOrFile(
    const WinHttpApi* api,
    const WCHAR* url,
    std::string* outBuf,
    HANDLE hOutFile,
    WCHAR* outErr,
    DWORD errMaxLen
) {
    WCHAR host[256] = {0};
    WCHAR path[1024] = {0};
    WCHAR extra[512] = {0};
    KpUrlComponents uc = {0};
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 512;

    if (!api->CrackUrl(url, 0, 0, &uc)) {
        swprintf_s(outErr, errMaxLen, L"Invalid download URL.");
        return false;
    }
    if (uc.nScheme != 2 /* INTERNET_SCHEME_HTTPS */) {
        swprintf_s(outErr, errMaxLen, L"Refusing non-HTTPS URL.");
        return false;
    }

    std::wstring fullPath = path;
    fullPath += extra;

    HINTERNET hSession = api->Open(L"KerkenezPeripheral/" APP_VERSION_W,
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        swprintf_s(outErr, errMaxLen, L"WinHTTP session failed.");
        return false;
    }

    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    api->SetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));

    HINTERNET hConn = api->Connect(hSession, host, uc.nPort, 0);
    if (!hConn) {
        api->CloseHandleFn(hSession);
        swprintf_s(outErr, errMaxLen, L"Failed to connect to GitHub.");
        return false;
    }

    HINTERNET hReq = api->OpenRequest(hConn, L"GET", fullPath.c_str(), NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hReq) {
        api->CloseHandleFn(hConn);
        api->CloseHandleFn(hSession);
        swprintf_s(outErr, errMaxLen, L"Failed to open HTTPS request.");
        return false;
    }

    bool ok = false;
    if (api->SendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        api->ReceiveResponse(hReq, NULL)) {
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        api->QueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &statusSize, NULL);
        if (status == 200) {
            ok = true;
            DWORD avail = 0;
            while (api->QueryDataAvailable(hReq, &avail) && avail > 0) {
                DWORD chunk = (avail > 65536) ? 65536 : avail;
                std::vector<BYTE> buf(chunk);
                DWORD read = 0;
                if (!api->ReadData(hReq, buf.data(), chunk, &read) || read == 0) {
                    ok = false;
                    break;
                }
                if (outBuf) {
                    outBuf->append((const char*)buf.data(), read);
                    if (outBuf->size() > 262144) {
                        ok = false;
                        break;
                    }
                }
                if (hOutFile != INVALID_HANDLE_VALUE) {
                    DWORD written = 0;
                    if (!WriteFile(hOutFile, buf.data(), read, &written, NULL) || written != read) {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) swprintf_s(outErr, errMaxLen, L"Download interrupted.");
        } else if (status == 404) {
            swprintf_s(outErr, errMaxLen, L"Release asset v%s not found on GitHub.", APP_VERSION_W);
        } else {
            swprintf_s(outErr, errMaxLen, L"HTTP error %lu downloading release.", status);
        }
    } else {
        swprintf_s(outErr, errMaxLen, L"Network request failed (check internet).");
    }

    api->CloseHandleFn(hReq);
    api->CloseHandleFn(hConn);
    api->CloseHandleFn(hSession);
    return ok;
}

static bool ComputeFileSha256Hex(const WCHAR* filePath, char outHex[65]) {
    outHex[0] = '\0';
    HMODULE hBcrypt = LoadLibraryW(L"bcrypt.dll");
    if (!hBcrypt) return false;

    auto fnOpenAlg = (PFN_BCryptOpenAlgorithmProvider)GetProcAddress(hBcrypt, "BCryptOpenAlgorithmProvider");
    auto fnCloseAlg = (PFN_BCryptCloseAlgorithmProvider)GetProcAddress(hBcrypt, "BCryptCloseAlgorithmProvider");
    auto fnCreateHash = (PFN_BCryptCreateHash)GetProcAddress(hBcrypt, "BCryptCreateHash");
    auto fnHashData = (PFN_BCryptHashData)GetProcAddress(hBcrypt, "BCryptHashData");
    auto fnFinishHash = (PFN_BCryptFinishHash)GetProcAddress(hBcrypt, "BCryptFinishHash");
    auto fnDestroyHash = (PFN_BCryptDestroyHash)GetProcAddress(hBcrypt, "BCryptDestroyHash");

    if (!fnOpenAlg || !fnCloseAlg || !fnCreateHash || !fnHashData || !fnFinishHash || !fnDestroyHash) {
        FreeLibrary(hBcrypt);
        return false;
    }

    bool ok = false;
    LPVOID hAlg = NULL;
    LPVOID hHash = NULL;
    HANDLE hFile = INVALID_HANDLE_VALUE;

    if (BCRYPT_SUCCESS(fnOpenAlg(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0)) &&
        BCRYPT_SUCCESS(fnCreateHash(hAlg, &hHash, NULL, 0, NULL, 0, 0))) {
        hFile = CreateFileW(filePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile != INVALID_HANDLE_VALUE) {
            BYTE buf[32768];
            DWORD read = 0;
            bool hashOk = true;
            while (ReadFile(hFile, buf, sizeof(buf), &read, NULL) && read > 0) {
                if (!BCRYPT_SUCCESS(fnHashData(hHash, buf, read, 0))) {
                    hashOk = false;
                    break;
                }
            }
            if (hashOk) {
                BYTE digest[32] = {0};
                if (BCRYPT_SUCCESS(fnFinishHash(hHash, digest, 32, 0))) {
                    static const char HEX[] = "0123456789abcdef";
                    for (int i = 0; i < 32; i++) {
                        outHex[i * 2] = HEX[(digest[i] >> 4) & 0xF];
                        outHex[i * 2 + 1] = HEX[digest[i] & 0xF];
                    }
                    outHex[64] = '\0';
                    ok = true;
                }
            }
            CloseHandle(hFile);
        }
    }

    if (hHash) fnDestroyHash(hHash);
    if (hAlg) fnCloseAlg(hAlg, 0);
    FreeLibrary(hBcrypt);
    return ok;
}

bool InstallOrUpdateCliSync(WCHAR* outMsg, DWORD msgMaxLen) {
    if (outMsg && msgMaxLen > 0) outMsg[0] = L'\0';

    WCHAR binDir[MAX_PATH] = {0};
    WCHAR targetExe[MAX_PATH] = {0};
    if (!GetSuiteCliBinDir(binDir, MAX_PATH) || !GetSuiteCliExePath(targetExe, MAX_PATH)) {
        swprintf_s(outMsg, msgMaxLen, L"Unable to resolve LOCALAPPDATA bin path.");
        return false;
    }

    WinHttpApi api;
    if (!LoadWinHttp(&api)) {
        swprintf_s(outMsg, msgMaxLen, L"Failed to load WinHTTP.");
        return false;
    }

    WCHAR shaUrl[512];
    WCHAR exeUrl[512];
    swprintf_s(shaUrl, 512, L"https://github.com/KerkenezDev/KerkenezPeripheral/releases/download/v%s/kperipheral.exe.sha256", APP_VERSION_W);
    swprintf_s(exeUrl, 512, L"https://github.com/KerkenezDev/KerkenezPeripheral/releases/download/v%s/kperipheral.exe", APP_VERSION_W);

    std::string manifestText;
    WCHAR err[256] = {0};
    if (!HttpDownloadToBufferOrFile(&api, shaUrl, &manifestText, INVALID_HANDLE_VALUE, err, 256)) {
        FreeLibrary(api.mod);
        swprintf_s(outMsg, msgMaxLen, L"%s", err);
        return false;
    }

    char expectedHex[65] = {0};
    if (!ParseExpectedSha256Manifest(manifestText, "kperipheral.exe", expectedHex)) {
        FreeLibrary(api.mod);
        swprintf_s(outMsg, msgMaxLen, L"Checksum file was malformed.");
        return false;
    }

    EnsureDirRecursiveW(binDir);
    WCHAR tmpExe[MAX_PATH];
    swprintf_s(tmpExe, MAX_PATH, L"%s.tmp.%lu", targetExe, GetCurrentProcessId());
    HANDLE hFile = CreateFileW(tmpExe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        FreeLibrary(api.mod);
        swprintf_s(outMsg, msgMaxLen, L"Failed to create temporary CLI file.");
        return false;
    }

    bool dlOk = HttpDownloadToBufferOrFile(&api, exeUrl, NULL, hFile, err, 256);
    FlushFileBuffers(hFile);
    CloseHandle(hFile);
    FreeLibrary(api.mod);

    if (!dlOk) {
        DeleteFileW(tmpExe);
        swprintf_s(outMsg, msgMaxLen, L"%s", err);
        return false;
    }

    char actualHex[65] = {0};
    if (!ComputeFileSha256Hex(tmpExe, actualHex) || _stricmp(actualHex, expectedHex) != 0) {
        DeleteFileW(tmpExe);
        swprintf_s(outMsg, msgMaxLen, L"SHA-256 verification failed. Deleted file.");
        return false;
    }

    if (!MoveFileExW(tmpExe, targetExe, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpExe);
        swprintf_s(outMsg, msgMaxLen, L"Failed to replace kperipheral.exe (in use?).");
        return false;
    }

    WriteInstalledCliVersion(APP_VERSION_W);
    EnsureSuiteBinOnUserPath(binDir);
    swprintf_s(outMsg, msgMaxLen, L"Installed kperipheral v%s.", APP_VERSION_W);
    return true;
}

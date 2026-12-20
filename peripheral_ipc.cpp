#include "peripheral_ipc.h"

#include <sddl.h>
#include <stdio.h>
#include <process.h>

#pragma comment(lib, "advapi32.lib")

#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

static IpcServerCallbacks g_callbacks = {0};
static HANDLE g_stopEvent = NULL;
static HANDLE g_serverThread = NULL;
static volatile LONG g_running = 0;

bool GetIpcPipeName(WCHAR* outPipeName, DWORD maxLen) {
    WCHAR user[128] = {0};
    DWORD userLen = 128;
    if (!GetUserNameW(user, &userLen) || user[0] == L'\0') {
        wcscpy_s(user, 128, L"default");
    }
    for (int i = 0; user[i] != L'\0'; i++) {
        WCHAR c = user[i];
        bool ok = (c >= L'A' && c <= L'Z') ||
                  (c >= L'a' && c <= L'z') ||
                  (c >= L'0' && c <= L'9') ||
                  c == L'_' || c == L'-';
        if (!ok) user[i] = L'_';
    }
    swprintf_s(outPipeName, maxLen, L"\\\\.\\pipe\\KerkenezPeripheral_IPC_%s", user);
    return true;
}

static bool CreateCurrentUserSecurityAttributes(SECURITY_ATTRIBUTES* outSa, PSECURITY_DESCRIPTOR* outSd) {
    *outSd = NULL;
    memset(outSa, 0, sizeof(SECURITY_ATTRIBUTES));
    outSa->nLength = sizeof(SECURITY_ATTRIBUTES);
    outSa->bInheritHandle = FALSE;

    HANDLE hToken = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }

    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, NULL, 0, &needed);
    if (needed == 0) {
        CloseHandle(hToken);
        return false;
    }

    BYTE* buf = (BYTE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, needed);
    if (!buf) {
        CloseHandle(hToken);
        return false;
    }

    BOOL ok = GetTokenInformation(hToken, TokenUser, buf, needed, &needed);
    CloseHandle(hToken);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, buf);
        return false;
    }

    TOKEN_USER* tu = (TOKEN_USER*)buf;
    LPWSTR sidStr = NULL;
    if (!ConvertSidToStringSidW(tu->User.Sid, &sidStr)) {
        HeapFree(GetProcessHeap(), 0, buf);
        return false;
    }

    WCHAR sddl[256];
    swprintf_s(sddl, 256, L"D:P(A;;GA;;;%s)", sidStr);
    LocalFree(sidStr);
    HeapFree(GetProcessHeap(), 0, buf);

    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, outSd, NULL)) {
        *outSd = NULL;
        return false;
    }

    outSa->lpSecurityDescriptor = *outSd;
    return true;
}

static std::string DispatchIpcRequest(const std::string& rawReq) {
    std::string cmd = rawReq;
    while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' ' || cmd.back() == '\t')) {
        cmd.pop_back();
    }
    size_t start = 0;
    while (start < cmd.size() && (cmd[start] == ' ' || cmd[start] == '\t')) start++;
    if (start > 0) cmd = cmd.substr(start);

    if (cmd == "PING") {
        char buf[128];
        sprintf_s(buf, sizeof(buf), "{\"ok\":true,\"pid\":%lu,\"version\":\"%s\"}", GetCurrentProcessId(), APP_VERSION_A);
        return std::string(buf);
    }
    if (cmd == "STATUS") {
        if (g_callbacks.onStatus) return g_callbacks.onStatus(g_callbacks.context);
        return "{\"ok\":false,\"code\":\"RUNTIME_ERROR\",\"error\":\"Status handler unavailable.\"}";
    }
    if (cmd == "REFRESH") {
        if (g_callbacks.onRefresh) return g_callbacks.onRefresh(g_callbacks.context);
        return "{\"ok\":false,\"code\":\"RUNTIME_ERROR\",\"error\":\"Refresh handler unavailable.\"}";
    }
    if (cmd == "CONFIG_RELOAD") {
        if (g_callbacks.onConfigReload) return g_callbacks.onConfigReload(g_callbacks.context);
        return "{\"ok\":true}";
    }
    if (cmd.rfind("RENAME ", 0) == 0) {
        std::string payload = cmd.substr(7);
        size_t tab = payload.find('\t');
        if (g_callbacks.onRename && !payload.empty()) {
            std::string id = (tab != std::string::npos) ? payload.substr(0, tab) : payload;
            std::string name = (tab != std::string::npos) ? payload.substr(tab + 1) : std::string();
            g_callbacks.onRename(g_callbacks.context, id.c_str(), name.c_str());
        }
        return "{\"ok\":true}";
    }
    if (cmd.rfind("TOGGLE_IGNORE ", 0) == 0) {
        std::string id = cmd.substr(14);
        if (!id.empty() && g_callbacks.onToggleIgnore) {
            g_callbacks.onToggleIgnore(g_callbacks.context, id.c_str());
        }
        return "{\"ok\":true}";
    }
    if (cmd.rfind("SET_HIDDEN ", 0) == 0) {
        std::string payload = cmd.substr(11);
        size_t tab = payload.find('\t');
        if (tab != std::string::npos && g_callbacks.onSetHidden) {
            std::string id = payload.substr(0, tab);
            bool hidden = (payload.substr(tab + 1) == "1");
            g_callbacks.onSetHidden(g_callbacks.context, id.c_str(), hidden);
        }
        return "{\"ok\":true}";
    }
    if (cmd == "CLEAR_DEVICES") {
        if (g_callbacks.onClearDevices) g_callbacks.onClearDevices(g_callbacks.context);
        return "{\"ok\":true}";
    }
    if (cmd == "STOP") {
        if (g_callbacks.onStop) g_callbacks.onStop(g_callbacks.context);
        return "{\"ok\":true}";
    }
    return "{\"ok\":false,\"code\":\"UNKNOWN_COMMAND\",\"error\":\"Unknown IPC command.\"}";
}

static bool ReadLineOverlapped(HANDLE hPipe, std::string* outLine, DWORD timeoutMs) {
    outLine->clear();
    char buf[512];
    OVERLAPPED ov = {0};
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return false;

    DWORD deadline = GetTickCount() + timeoutMs;
    while (outLine->size() < 4096) {
        DWORD now = GetTickCount();
        DWORD rem = (now < deadline) ? (deadline - now) : 0;
        if (rem == 0) break;

        ResetEvent(ov.hEvent);
        DWORD readBytes = 0;
        BOOL ok = ReadFile(hPipe, buf, sizeof(buf), &readBytes, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { ov.hEvent, g_stopEvent };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, rem);
                if (w != WAIT_OBJECT_0) {
                    CancelIo(hPipe);
                    GetOverlappedResult(hPipe, &ov, &readBytes, TRUE);
                    break;
                }
                if (!GetOverlappedResult(hPipe, &ov, &readBytes, FALSE)) break;
            } else {
                break;
            }
        }
        if (readBytes == 0) break;

        bool gotNewline = false;
        for (DWORD i = 0; i < readBytes; i++) {
            if (buf[i] == '\n') {
                gotNewline = true;
                break;
            }
            outLine->push_back(buf[i]);
        }
        if (gotNewline) {
            CloseHandle(ov.hEvent);
            return true;
        }
    }

    CloseHandle(ov.hEvent);
    return !outLine->empty();
}

static bool WriteAllOverlapped(HANDLE hPipe, const char* data, DWORD len, DWORD timeoutMs) {
    OVERLAPPED ov = {0};
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return false;

    DWORD total = 0;
    while (total < len) {
        ResetEvent(ov.hEvent);
        DWORD written = 0;
        BOOL ok = WriteFile(hPipe, data + total, len - total, &written, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD w = WaitForSingleObject(ov.hEvent, timeoutMs);
                if (w != WAIT_OBJECT_0) {
                    CancelIo(hPipe);
                    GetOverlappedResult(hPipe, &ov, &written, TRUE);
                    CloseHandle(ov.hEvent);
                    return false;
                }
                if (!GetOverlappedResult(hPipe, &ov, &written, FALSE)) {
                    CloseHandle(ov.hEvent);
                    return false;
                }
            } else {
                CloseHandle(ov.hEvent);
                return false;
            }
        }
        if (written == 0) break;
        total += written;
    }

    CloseHandle(ov.hEvent);
    return total == len;
}

static unsigned __stdcall IpcServerThreadProc(void* lpParam) {
    (void)lpParam;

    WCHAR pipeName[256];
    GetIpcPipeName(pipeName, 256);

    SECURITY_ATTRIBUTES sa = {0};
    PSECURITY_DESCRIPTOR pSd = NULL;
    bool hasSa = CreateCurrentUserSecurityAttributes(&sa, &pSd);

    HANDLE hConnectEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!hConnectEvent) {
        if (pSd) LocalFree(pSd);
        return 1;
    }

    while (InterlockedCompareExchange(&g_running, 1, 1) == 1) {
        HANDLE hPipe = CreateNamedPipeW(
            pipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4,
            65536,
            4096,
            1000,
            hasSa ? &sa : NULL
        );

        if (hPipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(g_stopEvent, 150) == WAIT_OBJECT_0) break;
            continue;
        }

        ResetEvent(hConnectEvent);
        OVERLAPPED ovConn = {0};
        ovConn.hEvent = hConnectEvent;

        BOOL connected = ConnectNamedPipe(hPipe, &ovConn);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { hConnectEvent, g_stopEvent };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(hPipe, &ovConn, &dummy, FALSE);
                } else {
                    CancelIo(hPipe);
                    DWORD dummy = 0;
                    GetOverlappedResult(hPipe, &ovConn, &dummy, TRUE);
                    CloseHandle(hPipe);
                    break;
                }
            }
        }

        if (connected) {
            std::string req;
            if (ReadLineOverlapped(hPipe, &req, 2000)) {
                std::string resp = DispatchIpcRequest(req);
                resp.push_back('\n');
                WriteAllOverlapped(hPipe, resp.c_str(), (DWORD)resp.size(), 5000);
                FlushFileBuffers(hPipe);
            }
            DisconnectNamedPipe(hPipe);
        }

        CloseHandle(hPipe);
    }

    CloseHandle(hConnectEvent);
    if (pSd) LocalFree(pSd);
    return 0;
}

bool StartIpcServer(const IpcServerCallbacks* callbacks) {
    if (InterlockedCompareExchange(&g_running, 1, 0) != 0) {
        return true;
    }

    g_callbacks = *callbacks;
    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_stopEvent) {
        InterlockedExchange(&g_running, 0);
        return false;
    }

    uintptr_t hThread = _beginthreadex(NULL, 0, IpcServerThreadProc, NULL, 0, NULL);
    if (!hThread) {
        CloseHandle(g_stopEvent);
        g_stopEvent = NULL;
        InterlockedExchange(&g_running, 0);
        return false;
    }
    g_serverThread = (HANDLE)hThread;
    return true;
}

void StopIpcServer() {
    if (InterlockedExchange(&g_running, 0) == 0) {
        return;
    }
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_serverThread) {
        WaitForSingleObject(g_serverThread, 2000);
        CloseHandle(g_serverThread);
        g_serverThread = NULL;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = NULL;
    }
}

IpcResult SendIpcCommand(const char* cmd, std::string* outResp, DWORD timeoutMs) {
    if (outResp) outResp->clear();

    WCHAR pipeName[256];
    GetIpcPipeName(pipeName, 256);

    DWORD deadline = GetTickCount() + timeoutMs;
    HANDLE hPipe = INVALID_HANDLE_VALUE;

    while (true) {
        hPipe = CreateFileW(
            pipeName,
            GENERIC_READ | GENERIC_WRITE,
            0,
            NULL,
            OPEN_EXISTING,
            0,
            NULL
        );
        if (hPipe != INVALID_HANDLE_VALUE) break;

        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            return IPC_OFFLINE;
        }
        if (err == ERROR_PIPE_BUSY) {
            DWORD now = GetTickCount();
            if (now >= deadline) return IPC_TIMEOUT;
            DWORD waitMs = deadline - now;
            if (waitMs > 1000) waitMs = 1000;
            if (!WaitNamedPipeW(pipeName, waitMs)) {
                DWORD wErr = GetLastError();
                if (wErr == ERROR_FILE_NOT_FOUND) return IPC_OFFLINE;
            }
            continue;
        }
        return IPC_ERROR;
    }

    std::string req(cmd);
    req.push_back('\n');

    DWORD written = 0;
    if (!WriteFile(hPipe, req.c_str(), (DWORD)req.size(), &written, NULL) || written != req.size()) {
        CloseHandle(hPipe);
        return IPC_ERROR;
    }

    std::string resp;
    char buf[4096];
    DWORD startTick = GetTickCount();
    while (resp.size() < 262144) {
        DWORD readBytes = 0;
        if (!ReadFile(hPipe, buf, sizeof(buf), &readBytes, NULL)) {
            DWORD err = GetLastError();
            if (err == ERROR_BROKEN_PIPE || err == ERROR_MORE_DATA) {
                if (readBytes > 0) resp.append(buf, readBytes);
                break;
            }
            CloseHandle(hPipe);
            return IPC_ERROR;
        }
        if (readBytes == 0) break;
        bool done = false;
        for (DWORD i = 0; i < readBytes; i++) {
            if (buf[i] == '\n') {
                done = true;
                break;
            }
            resp.push_back(buf[i]);
        }
        if (done) break;
        if ((GetTickCount() - startTick) > timeoutMs) {
            CloseHandle(hPipe);
            return IPC_TIMEOUT;
        }
    }

    CloseHandle(hPipe);
    if (outResp) *outResp = resp;
    return resp.empty() ? IPC_ERROR : IPC_OK;
}

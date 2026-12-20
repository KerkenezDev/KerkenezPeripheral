#ifndef PERIPHERAL_IPC_H
#define PERIPHERAL_IPC_H

#include "peripheral_core.h"
#include <string>

enum IpcResult {
    IPC_OK = 0,
    IPC_OFFLINE = 1,
    IPC_TIMEOUT = 2,
    IPC_ERROR = 3
};

struct IpcServerCallbacks {
    void* context;
    std::string (*onStatus)(void* ctx);
    std::string (*onRefresh)(void* ctx);
    std::string (*onConfigReload)(void* ctx);
    void (*onRename)(void* ctx, const char* idUtf8, const char* nameUtf8);
    void (*onToggleIgnore)(void* ctx, const char* idUtf8);
    void (*onSetHidden)(void* ctx, const char* idUtf8, bool hidden);
    void (*onClearDevices)(void* ctx);
    void (*onStop)(void* ctx);
};

bool GetIpcPipeName(WCHAR* outPipeName, DWORD maxLen);
bool StartIpcServer(const IpcServerCallbacks* callbacks);
void StopIpcServer();

IpcResult SendIpcCommand(const char* cmd, std::string* outResp, DWORD timeoutMs);

#endif // PERIPHERAL_IPC_H

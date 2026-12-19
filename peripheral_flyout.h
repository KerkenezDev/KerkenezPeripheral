#ifndef PERIPHERAL_FLYOUT_H
#define PERIPHERAL_FLYOUT_H

#include "peripheral_core.h"

struct FlyoutSnapshot {
    AppConfig config;
    bool autoStart;
    int deviceCount;
    PeripheralDevice devices[MAX_TRACKED_DEVICES];
};

struct FlyoutCallbacks {
    void* context;
    void (*getSnapshot)(void* ctx, FlyoutSnapshot* outSnap);
    void (*onRefresh)(void* ctx);
    void (*onClearDeviceList)(void* ctx);
    void (*onRenameDevice)(void* ctx, const WCHAR* persistentId, const WCHAR* newCustomName);
    void (*onToggleIgnore)(void* ctx, const WCHAR* persistentId);
    void (*onSetHidden)(void* ctx, const WCHAR* persistentId, bool hidden);
    void (*onSetInterval)(void* ctx, DWORD intervalMs);
    void (*onSetLowAlert)(void* ctx, int lowAlertPct);
    void (*onToggleAutoStart)(void* ctx);
    void (*onOpenConfigFolder)(void* ctx);
    void (*onExitApp)(void* ctx);
};

bool IsFlyoutOpen();
void ToggleFlyoutAt(HWND ownerHwnd, int screenX, int screenY, const FlyoutCallbacks* cb);
void NotifyFlyoutDataChanged();
void CloseFlyoutNow();

#endif // PERIPHERAL_FLYOUT_H

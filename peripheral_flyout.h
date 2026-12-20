#ifndef PERIPHERAL_FLYOUT_H
#define PERIPHERAL_FLYOUT_H

#include "peripheral_core.h"

#define FLYOUT_WINDOW_CLASS  L"KerkenezPeripheral_TintedGlassFlyout"
#define WM_APP_FLYOUT_CLOSED (WM_APP + 5)
#define WM_APP_FLYOUT_REFRESH (WM_APP + 20)

int RunFlyoutProcess(HINSTANCE hInstance, int anchorX, int anchorY);

#endif // PERIPHERAL_FLYOUT_H

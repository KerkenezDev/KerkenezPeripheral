#ifndef PERIPHERAL_CLI_INSTALLER_H
#define PERIPHERAL_CLI_INSTALLER_H

#include "peripheral_core.h"

enum CliInstallState {
    CLI_NOT_INSTALLED = 0,
    CLI_INSTALLED = 1,
    CLI_UPDATE_AVAILABLE = 2
};

CliInstallState GetCliInstallState(WCHAR* outInstalledVer, DWORD verMaxLen);
bool InstallOrUpdateCliSync(WCHAR* outMsg, DWORD msgMaxLen);

#endif // PERIPHERAL_CLI_INSTALLER_H

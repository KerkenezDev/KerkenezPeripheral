# KerkenezPeripheral

**KerkenezPeripheral** (formerly `KerkenezRazer`) is an ultra-lightweight, pure Win32 native battery monitor, system tray daemon, and companion CLI (`kperipheral.exe`) for wireless peripherals (mice, headsets, keyboards, gamepads, and more).

Designed as part of the **Kerkenez** tool suite, it provides real-time battery levels, charging status (OpenRazer `class 0x07, cmd 0x84`), low-battery alerts, custom device naming, and voice-agent-ready CLI output with virtually zero overhead.

---

## Features

- **Pure Native Win32 / C++**: Zero external runtimes, zero third-party dependencies.
- **Multi-Vendor Wireless Support**:
  - **Razer** wireless mice, headsets, and keyboards (OpenRazer 91-byte feature reports with charge level `0x80` and charging status `0x84`, plus BlackShark 64-byte HID reports).
  - **Keychron** 2.4 GHz wireless mice (e.g., Keychron M6 via vendor HID `0xFFC1`).
  - **Bluetooth LE Battery Service** (GATT `0x180F` / `0x2A19` — Xbox controllers, BT mice/keyboards/headsets).
  - **Standard USB HID Power / Battery** (`0x84` Power Device, `0x85` Battery System, `0x0C` Consumer Control).
- **Multi-Device Tracking & Container ID Deduplication**: Tracks up to 32 simultaneous peripherals with smooth expandable dropdowns for inline renaming, ignoring, and hiding (with confirmation & Unhide drawer in Settings).
- **Lazy-Loaded TintedGlass Tray Flyout**: Windhawk-style frosted Acrylic popup matching `KerkenezVault` and `KerkenezMusic` — zero UI/DWM/DIB resources sit in memory while closed, and everything unloads + trims the working set immediately on dismiss.
- **Built-in CLI Installer**: One-click `Install CLI` / `Update CLI` / `CLI Installed` button in Settings backed by `HKCU\Software\Kerkenez\Peripheral\CliVersion` with HTTPS + SHA-256 verification.
- **Configurable Low-Battery Alerts**: Suppresses alerts while charging, persists `LowBatteryAlertPct` (default `15%`, reset hysteresis `+5%`).
- **Companion Console CLI (`kperipheral.exe`)**:
  - Adheres to the Kerkenez Suite CLI & Voice Agent Contract (`v1`).
  - Talks to the running tray daemon over a same-user ACL Named Pipe (`\\.\pipe\KerkenezPeripheral_IPC_<user>`) with automatic fallback to `state.json` or direct one-shot HID/BLE queries.
  - Supports `--json`, `--speech`, `--manifest`, `--skill`, `--version`, `--help`, and `--data-dir` (omits `--mcp` by design).

---

## Companion CLI (`kperipheral.exe`)

Install `kperipheral.exe` to `%LOCALAPPDATA%\Programs\Kerkenez\bin\kperipheral.exe`.

### Read Commands
```powershell
kperipheral status [--fresh] [--json] [--speech]
kperipheral battery [mouse|headset|keyboard|controller|all|<name>] [--fresh] [--json] [--speech]
kperipheral devices [--json]
kperipheral config get [--json]
```

### Mutating Commands (`impact: "low"`)
```powershell
kperipheral refresh [--json] [--speech]
kperipheral config set [--interval 1m|2m|5m|10m] [--autostart on|off] [--low-alert <5..50>] [--json]
kperipheral daemon <start|stop|restart|status> [--json]
```

### Agent Integration Flags
```powershell
kperipheral --manifest   # Declarative plugin.json (schema_version: 1) with dynamic hotwords
kperipheral --skill      # Bundled SKILL.md agent guide
kperipheral --version    # Semver output (supports --json)
```

---

## Configuration & Migration

Configuration and runtime state are stored atomically under:
```text
%APPDATA%\Kerkenez\peripheral\
```
- `config.json`: global settings (`RefreshIntervalMs`, `LowBatteryAlertPct`, `StartWithWindows`) and device list.
- `devices.json`: tracked devices, custom names, ignore flags, and last known battery levels.
- `state.json`: timestamped `snake_case` snapshot (`schema_version: 1`, `updated_at`, `daemon_pid`, `charging`, `state`).

**Automatic migration from `KerkenezRazer`:** On first launch, if `%APPDATA%\Kerkenez\peripheral\` has no `config.json`/`devices.json` yet, existing files from `%APPDATA%\Kerkenez\razer\` are copied non-destructively, and legacy `HKCU\...\Run` entries (`KerkenezRazer`, `Razer Charge`) are migrated cleanly to `KerkenezPeripheral`.

---

## Building Locally

### Prerequisites
- **Visual Studio 2022** (Build Tools, Community, Professional, or Enterprise) with C++ Desktop Development tools.

### Build
```cmd
build.bat
```
Or from a **Developer Command Prompt for VS**:
```cmd
rc /nologo /fo resource.res resource.rc
cl /nologo /EHsc /O2 /MT /W3 /DNDEBUG /Fe:KerkenezPeripheral.exe main.cpp peripheral_hid.cpp peripheral_state.cpp peripheral_ipc.cpp peripheral_cli_installer.cpp peripheral_flyout.cpp resource.res /link /SUBSYSTEM:WINDOWS
cl /nologo /EHsc /O2 /MT /W3 /DNDEBUG /Fe:kperipheral.exe cli_main.cpp peripheral_hid.cpp peripheral_state.cpp peripheral_ipc.cpp /link /SUBSYSTEM:CONSOLE
```

---

## Contributing Device Telemetry

Want additional wireless hardware supported?

1. Capture a clean Wireshark / USBPcap trace filtered on your device's `usb.idVendor` while querying battery in the vendor app.
2. Export the capture as `.pcapng`.
3. Open an issue with your exact hardware model, firmware version, and capture.

---

## CI & GitHub Releases

- **CI:** [.github/workflows/build.yml](.github/workflows/build.yml) builds both `KerkenezPeripheral.exe` and `kperipheral.exe` on pushes and PRs to `main` and `dev`.
- **Releases:** [.github/workflows/release.yml](.github/workflows/release.yml) builds and publishes `KerkenezPeripheral.exe`, `kperipheral.exe`, SHA-256 checksums, and `KerkenezPeripheral.zip` automatically when pushing a `v*` tag.

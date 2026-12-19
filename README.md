# KerkenezRazer

**KerkenezRazer** is an ultra-lightweight, pure Win32 native battery monitor and system tray companion for Razer and standard wireless peripherals (mice, headsets, keyboards, gamepads, and more).

Designed as part of the **Kerkenez** tool suite, it provides real-time battery status, low-battery notifications, custom device naming, and tray monitoring with virtually zero overhead.

---

### Contributing Device Telemetry (`KerkenezRazer`)

Want your Razer wireless hardware supported without running Synapse? Help us map the USB HID reports:

1. Capture a clean Wireshark / USBPcap trace filtered on `usb.idVendor == 0x1532` while launching Synapse once to let it query battery levels.
2. Export the capture as a `.pcapng` file.
3. Open an issue with your exact hardware model name, firmware version, and the attached capture.

Helps are heavily appreciated for the developments of this application.

---

## ⚡ Features

- **Pure Native Win32 / C++**: No Electron, no Chromium, no third-party runtimes. Memory consumption typically hovers around **~1 to 3 MB** of RAM.
- **Multiple Simultaneous Devices**:
  - Connect and monitor multiple wireless peripherals simultaneously.
  - Automatically identifies and groups physical hardware endpoints via Windows Container IDs and composite device topology to avoid duplicate entries.
- **Universal Non-Razer Standard Device Support**:
  - **Bluetooth LE Battery Service (GATT `0x180F` / `0x2A19`)**: Natively supports any standard Bluetooth LE device that adheres to standard Bluetooth SIG Battery Service (e.g., Xbox Wireless Controllers, Bluetooth mice, keyboards, and headsets).
  - **Standard USB HID Power Device & Battery Protocol**: Queries devices adhering to standard USB-IF HID specifications (Usage Pages `0x84` Power Device, `0x85` Battery System, and `0x0C` Consumer Control battery usages `0x83`/`0x44`/`0x84`).
  - Works out-of-the-box with any standard device with zero vendor-specific code!
- **Keychron Wireless Hardware Support**:
  - Keychron wireless mice (including Keychron M6 and M-series 2.4 GHz USB wireless receivers / dongles) via custom vendor HID endpoints (`0xFFC1` / `0x01`).
- **Razer Hardware Support**:
  - Wireless mice (DeathAdder, Viper, Basilisk, Naga, Cobra, etc. via OpenRazer feature reports).
  - Wireless headsets (BlackShark V2 HyperSpeed, BlackShark V2 Pro, Barracuda, and compatible models via HID reports).
  - Wireless keyboards (BlackWidow, DeathStalker, Huntsman, and compatible models).
- **Custom Device Renaming**:
  - Rename any detected peripheral directly from the tray context menu or the **🛠️ Tools ➔ ✏️ Rename Devices** submenu.
  - Native Win32 dialog with keyboard shortcuts (`Enter` to save, `Esc` to cancel, and **Reset to Default** option).
- **Ignore Devices from Tray Icon**:
  - Toggle peripherals in the **🛠️ Tools ➔ 🚫 Ignore Devices** submenu to prevent them from changing the system tray icon or triggering low-battery popups.
  - Ignored devices remain fully visible in the right-click menu with live battery status, tagged as `(Ignored)`.
- **Interactive System Tray Icon**:
  - Live tooltip listing all connected devices with custom names and real-time battery percentages.
  - Dynamic battery level icon reflecting the lowest connected device level.
  - Individual sleep mode indicators (`(Sleep)`) when peripherals enter power-saving states.
- **Per-Device Low Battery Notifications**:
  - Independent desktop toast alerts when any peripheral drops to 15% or below.
- **Configurable Refresh Intervals**:
  - 1 minute (default), 2 minutes, 5 minutes, or 10 minutes directly from the context menu.
- **Auto-Start with Windows**:
  - One-click toggle in the tray menu.
- **Centralized Configuration & Device Storage**:
  - Device registry and custom names are stored at `%APPDATA%\Kerkenez\razer\devices.json`.
  - App configuration is maintained at `%APPDATA%\Kerkenez\razer\config.json`.

---

## 🛠️ Configuration & Storage

Configuration and device settings are automatically maintained in JSON format under:
```text
%APPDATA%\Kerkenez\razer\
```

### `devices.json`
Stores tracked devices, custom names, last known battery levels, and connection statuses:
```json
{
  "devices": [
    {
      "id": "VID_1532_PID_00B7_8_1fc6dfb7_0",
      "containerId": "{D86431B6-A5F6-50F3-9F72-97BE7A719893}",
      "pid": "0x00B7",
      "type": "mouse",
      "defaultName": "Razer DeathAdder V3 Pro",
      "customName": "Main Gaming Mouse",
      "lastBattery": 92,
      "isConnected": true
    },
    {
      "id": "VID_1532_PID_0565_8_2dc6a837_0",
      "containerId": "{FEC3BF0F-2180-5CED-AEEB-DFB45C54FB17}",
      "pid": "0x0565",
      "type": "headset",
      "defaultName": "Razer BlackShark V2 HS 2.4",
      "customName": "Wireless Headset",
      "lastBattery": 66,
      "isConnected": true
    }
  ]
}
```

### `config.json`
Maintains global application settings alongside synchronized device lists:
```json
{
  "RefreshIntervalMs": 60000,
  "LastMouseBattery": 92,
  "LastHeadsetBattery": 66,
  "StartWithWindows": true,
  "devices": [ ... ]
}
```

---

## 🚀 Building Locally

### Prerequisites
- **Visual Studio 2022** (Build Tools, Community, Professional, or Enterprise) with C++ Desktop Development tools installed.

### Build Instructions
Run the automated build script:
```cmd
build.bat
```
Or compile directly from a **Developer Command Prompt for VS**:
```cmd
rc /nologo /fo resource.res resource.rc
cl /nologo /O2 /MT /W3 /DNDEBUG /Fe:KerkenezRazer.exe main.cpp resource.res /link /SUBSYSTEM:WINDOWS
```

This compiles a standalone `KerkenezRazer.exe` with embedded icon resources.

---

## 🤖 CI / GitHub Actions

Automated builds and executable artifacts are produced on every push to the `main` branch via [.github/workflows/build.yml](.github/workflows/build.yml).

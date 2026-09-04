# KerkenezRazer

**KerkenezRazer** is an ultra-lightweight, pure Win32 native battery monitor and system tray companion for Razer wireless peripherals (mice and headsets).

Designed as part of the **Kerkenez** tool suite, it provides real-time battery status, low-battery notifications, and tray monitoring with virtually zero overhead.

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
- **Razer Peripherals Support**:
  - Wireless mice (DeathAdder, Viper, Basilisk, etc. via OpenRazer feature reports).
  - Wireless headsets (BlackShark V2 Pro and compatible models via HID reports).
  - Only guaranteed to work models are DeathAdder v3 Pro and Blackshark v2 hyperspeed, for any other I need Telemetry
- **Interactive System Tray Icon**:
  - Live tooltip with individual mouse and headset battery percentages.
  - Dynamic battery level icon reflecting the lowest connected device level.
  - Sleep mode indicators when devices enter power-saving states.
- **Low Battery Toast Notifications**:
  - Alerts you when battery drops to 15% or below.
- **Configurable Refresh Intervals**:
  - 1 minute (default), 2 minutes, 5 minutes, or 10 minutes directly from the context menu.
- **Auto-Start with Windows**:
  - One-click toggle in the tray menu.
- **Centralized Configuration**:
  - Configuration is stored cleanly at `%APPDATA%\Kerkenez\razer\config.json`.

---

## 🛠️ Configuration

Configuration is automatically maintained in JSON format at:
```text
%APPDATA%\Kerkenez\razer\config.json
```

Example `config.json`:
```json
{
  "RefreshIntervalMs": 60000,
  "LastMouseBattery": 85,
  "LastHeadsetBattery": 90,
  "StartWithWindows": true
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

# PeriRing 2.0 Native Daemon (`native/`)

This directory contains the **C++20 / Win32 / Direct2D resident tray daemon (`PeriRing.exe`)** and **core protocol library (`periring_core`)** for PeriRing 2.0. It stays resident in the Windows system tray with 0% idle CPU and minimal private memory (no .NET, WinUI, or D3D11 loaded while idle), and launches the WinUI 3 Fluent flyout (`BatteryDisplay.exe`) on demand over a local Named Pipe IPC channel, exiting the UI process as soon as the flyout closes.

[Project README](../README.md) / [简体中文](README.zh-CN.md) / [Custom Device Catalog](data/README.md) / [Contributing](CONTRIBUTING.md)

## Key Responsibilities

- **Zero-Runtime-Dependency Resident Core**: Links only standard Windows system DLLs while covering **115+ brands / 597 protocol entries / 5 OEM platforms** (CompX, Nordic, Telink, Realtek, Sinowealth), NearLink, Bluetooth GATT, AirPods TWS, and XInput controllers.
- **Dual Taskbar Modes & Instant Hover Card**: Renders DPI-aware aggregated rings (Segmented, Concentric, Dot Ring) and per-device pinned numeric badges, plus an instant Direct2D hover card and keyboard-navigable context menu.
- **Secure Local IPC & On-Demand UI Launcher**: Uses `PIPE_REJECT_REMOTE_CLIENTS`, current-user SID DACL, and a per-session 128-bit random auth token to drive the on-demand WinUI 3 panel cleanly with 300ms toggle-race protection.
- **Event-Driven & Native Updater**: `RegisterDeviceNotificationW` hotplug detection, lock-screen pause, fullscreen game DND (`SHQueryUserNotificationState`), and WinHTTP + CNG SHA-256 updates.

## Build & Test

```powershell
# MinGW-w64 + Ninja
cmake -S native -B native/build-sw -G Ninja -DCMAKE_BUILD_TYPE=Release -DPR_BUILD_TESTS=ON
cmake --build native/build-sw --parallel
ctest --test-dir native/build-sw --output-on-failure

# Visual Studio 2022 (MSVC)
cmake -S native -B native/build-msvc -G "Visual Studio 17 2022" -A x64 -DPR_BUILD_TESTS=ON
cmake --build native/build-msvc --config Release --parallel
ctest --test-dir native/build-msvc -C Release --output-on-failure
```

## License

Licensed under the GNU General Public License v3.0 ([LICENSE](../LICENSE)).

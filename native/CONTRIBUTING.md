# Contributing to PeriRing 2.0

Thank you for helping expand PeriRing's native peripheral support and user experience!

## Architecture Overview

PeriRing 2.0 is split along a strict C ABI boundary ([periring_core.h](include/periring_core.h)):

- **Frontend (`native/src/ui/`, `native/src/i18n/`)**: Pure Win32 + Direct2D 1.1 / DirectWrite tray host, aggregated ring and per-device numeric taskbar icons, Fluent hover card, flyout panel, and interactive 7-day battery trend charts.
- **Backend (`native/src/core/`, `native/src/protocols/`, `native/src/storage/`)**: Native Windows HID / SetupAPI / Bluetooth / BLE GATT / HFP / XInput / Standard Battery / Flydigi providers, declarative JSON device catalog, 7-day journal & endurance math, alert engine (with fullscreen game DND), and WinHTTP + CNG SHA256 updater.
- **Unit Tests (`native/tests/`)**: Standalone CTest runner (`periring_tests.exe`) testing protocol parsers with mock `IHidSession` fixtures, storage, alerts, and C ABI integration.

## Adding a New Wireless Peripheral Without Recompiling

If your mouse, keyboard, or headset uses an already-supported protocol family (`compx`, `nordic`, `telink`, `realtek`, `sinowealth`, `razer`, `asus`, `steelseries`, `logitech`, `corsair`, `nearlink`), you can test it immediately by placing a `custom-devices.json` file in your PeriRing data directory (`%LOCALAPPDATA%\PeriRing\custom-devices.json`, or `data\custom-devices.json` in portable mode):

```json
[
  {
    "brand": "ExampleBrand",
    "name": "Example Mouse Wireless",
    "vendor": "0x373B",
    "product": "0x1216",
    "protocol": "nordic",
    "transport": "2.4G",
    "icon": "mouse"
  }
]
```

Once verified on real hardware, open a Pull Request adding the entry to `native/data/devices.json` (plus a unit test vector in `native/tests/protocol_tests.cpp` if introducing a new protocol parser).

## Building and Testing Locally

### MinGW-w64 (MSYS2)

```powershell
cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure
```

### Visual Studio (MSVC)

```powershell
cmake -S native -B native/build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build native/build-msvc --config Release
ctest --test-dir native/build-msvc -C Release --output-on-failure
```

## Protocol Safety Policy

- PeriRing is strictly **read-only** for battery telemetry. Do not send configuration, DPI, LED, macro, or firmware-flashing commands.
- Do not blindly broadcast vendor HID reports to unknown VID/PID devices. Match explicit catalog rules or verified read-only HID usage pages.

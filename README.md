# HIDWarp

Type on your phone, tablet or another computer with the keyboard of your Windows PC.

An ESP32-C6 appears as an ordinary Bluetooth LE keyboard on up to three hosts. A tray app on
the PC captures the keyboard and forwards it over USB to whichever host you pick. Nothing is
installed on the hosts.

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/img/architecture-dark.svg">
    <img alt="Keyboard → Windows PC (hidwarp-tray) → USB → ESP32-C6 (HIDWarp) → BLE → hosts 1, 2, 3" src="docs/img/architecture-light.svg">
  </picture>
</p>

## Features

* **Switch with one key:**

  | keys | action |
  |---|---|
  | tap <kbd>Right Ctrl</kbd> | toggle between Windows and the last host |
  | <kbd>Right Ctrl</kbd> + <kbd>1</kbd> / <kbd>2</kbd> / <kbd>3</kbd> | type on host 1, 2 or 3 |
  | <kbd>Right Ctrl</kbd> + <kbd>0</kbd> | back to Windows |

* **Keys map by position:** the host's own layout applies. Media keys work too.
* **Three pairing profiles,** each with its own BLE identity. Pairing happens only in an
  explicit window, with passkey entry or Just Works, from the tray app.
* **Status LED** on the board: the colour shows the profile (🔵 1, 🟢 2, 🟣 3), the
  pattern shows the link state, and 🔴 means an error. The <kbd>BOOT</kbd> button switches
  or pairs profiles.

## Components

| part | what | docs |
|---|---|---|
| `firmware/` | ESP32-C6 firmware (ESP-IDF v6.0, NimBLE): HID over GATT, profiles, pairing, keepalive watchdog | [firmware](docs/firmware.md), [architecture](docs/architecture.md) |
| `cli/` | `hidwarp` CLI and library (Rust; Windows, Linux, macOS): status, pairing, typing, monitor, config | [CLI](docs/cli.md) |
| `tray/` | `hidwarp-tray`, the Windows app (Rust, Win32) | [tray app](docs/tray.md) |
| `tray-cpp/` | the same app in C++23 on plain Win32, an experiment to compare the two | [README](tray-cpp/README.md) |
| `host/` | the firmware core built natively: unit tests and a PTY simulator | [testing](docs/testing.md) |
| `proto/` | protocol reference and shared test vectors | [protocol](docs/protocol.md) |

## Install

Download the files from the [latest release](https://github.com/sigman78/hidwarp/releases/latest).

1. **Flash the board** (ESP32-C6 with USB-C) using Espressif's
   [esptool](https://docs.espressif.com/projects/esptool/): `pip install esptool`, then with
   your port and the downloaded file:

   ```powershell
   python -m esptool --chip esp32c6 -p COM5 write-flash 0x0 hidwarp-0.1.0-esp32c6.hex
   ```

   The same command updates a board later and keeps its pairings and settings. Exit the tray
   app first, because it holds the port.

2. **Start the tray app:** unzip the Windows file and run `hidwarp-tray.exe`. The programs are
   not signed, so Windows may show a SmartScreen warning.
3. **Pair a host:** right-click the tray icon → **Pair a host**. See [tray app](docs/tray.md).

## Build from source

Firmware and CLI on Linux ([setup](docs/setup.md)):

```bash
tools/setup.sh && . tools/env.sh   # repo-local ESP-IDF + uv in .sdk/
make test                          # host-side tests
make fw && make flash
make cli
cli/target/release/hidwarp pair 1 --label laptop
```

Tray app on Windows (Rust):

```powershell
cd tray; cargo build --release
.\target\release\hidwarp-tray.exe --port COM5   # your port; remembered
```

## License

[MIT](LICENSE). Releases include the licenses of the third-party software they contain.

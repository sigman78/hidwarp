# HIDWarp

Type on your phone, tablet or another computer with the keyboard of your Windows PC.

An ESP32-C6 appears as an ordinary Bluetooth LE keyboard on up to three hosts. A tray app on
the PC captures the keyboard and forwards it over USB to whichever host you pick. Nothing is
installed on the hosts.

```mermaid
flowchart LR
    kbd["Keyboard"] --> pc["Windows PC<br/>hidwarp-tray"]
    pc -- "USB serial" --> dev["ESP32-C6<br/>HIDWarp firmware"]
    dev -. "BLE HID" .-> h1["Host 1"]
    dev -.-> h2["Host 2"]
    dev -.-> h3["Host 3"]
```

## Features

* **Switch with one key:** tap Right Ctrl to toggle between Windows and the last host;
  Right Ctrl+1/2/3 picks a host, Right Ctrl+0 goes back to Windows.
* **Keys map by position:** the host's own layout applies. Media keys work too.
* **Hard to type into the wrong machine:** tray icon and on-screen indicator in the host's
  colour, a banner on every switch, and Caps Lock mirrored to the PC's keyboard LED.
* **Keys are never lost:** if the device or host goes away, keys go back to Windows at once.
  Keys typed during a switch are queued until the host is ready.
* **Three pairing profiles,** each with its own BLE identity. Pairing happens only in an
  explicit window, with passkey entry or Just Works, from the tray app.
* **Status LED** on the board: colour = profile (blue, green, magenta), pattern = link state,
  red = error. The BOOT button switches or pairs profiles.

## Components

| part | what | docs |
|---|---|---|
| `firmware/` | ESP32-C6 firmware (ESP-IDF v6.0, NimBLE): HID over GATT, profiles, pairing, keepalive watchdog | [firmware](docs/firmware.md), [architecture](docs/architecture.md) |
| `cli/` | `hidwarp` CLI and library (Rust; Windows, Linux, macOS): status, pairing, typing, monitor, config | [CLI](docs/cli.md) |
| `tray/` | `hidwarp-tray`, the Windows app (Rust, Win32) | [tray app](docs/tray.md) |
| `tray-cpp/` | the same app in C++23 on plain Win32, an experiment to compare the two | [README](tray-cpp/README.md) |
| `host/` | the firmware core built natively: unit tests and a PTY simulator | [testing](docs/testing.md) |
| `proto/` | protocol reference and shared test vectors | [protocol](docs/protocol.md) |

## Quick start

Firmware and CLI on Linux ([setup](docs/setup.md)):

```bash
tools/setup.sh && . tools/env.sh   # repo-local ESP-IDF + uv in .sdk/
make test                          # C core, vectors, CLI ↔ simulator
make fw && make flash
make cli
cli/target/release/hidwarp pair 1 --label laptop
```

No board? `make sim` runs the firmware core behind a PTY that the CLI can open.

Tray app on Windows (Rust with the MSVC toolchain):

```powershell
cd tray; cargo build --release
.\target\release\hidwarp-tray.exe --port COM5   # your port; remembered
```

## Not done yet

* Keep all three hosts connected for instant switching (one advertising set per identity).
* Mouse forwarding.
* Firmware update through the CLI (`idf.py flash` works over the same cable today).
* Hosts not tried yet: Windows, macOS, iOS.

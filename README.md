# blekbd

A switchable **Bluetooth LE keyboard bridge**. An ESP32-C6 shows up as a standard BLE HID
keyboard on up to three host devices. A PC sends it keystrokes over USB.

```
keyboard ─▶ Windows PC ──USB──▶ ESP32-C6 ══BLE══▶ host 1 / 2 / 3
            (blekbd app)        (blekbd fw)
```

**Status:** phase 1. This includes the firmware, the protocol, a test CLI and a simulator.
Host-side tests pass, and it is verified on an ESP32-C6 with an Android phone (pairing, typing,
reconnect, switching). Other hosts are pending. See [docs/plan.md](docs/plan.md).

## Features

**Firmware** (ESP32-C6, ESP-IDF v6.0.3, NimBLE)

* HID over GATT: keyboard + consumer control, boot protocol, LED output
* 3 persistent pairing profiles, each with its own BLE identity, switched exclusively
* Pairing only in an explicit window, with passkey entry (or Just Works)
* Link-state events, forwarded logs, and a keepalive watchdog against stuck keys
* RGB status LED (colour = profile: blue/green/magenta, pattern = link state); the BOOT button switches or pairs
  profiles

**Protocol:** COBS + CRC16 frames over the native USB Serial/JTAG port, with
request/response and events. See [docs/protocol.md](docs/protocol.md).

**`blekbd` CLI** (Rust, Windows/Linux/macOS): `status`, `monitor`, `pair`, `select`,
`unpair`, `type`, `key`, `media`, `live`, `config`, `ping`, …

## Quick start

```bash
tools/setup.sh && . tools/env.sh   # repo-local ESP-IDF + uv into .sdk/
make test                          # host tests: C core, vectors, CLI ↔ simulator e2e
make fw && make flash              # build + flash the ESP32-C6
make cli
cli/target/release/blekbd pair 1 --label laptop
cli/target/release/blekbd type -w 5 "hello"
```

No board? Run `make sim` and point the CLI at the printed PTY.

## Docs

| doc | contents |
|---|---|
| [plan](docs/plan.md) | roadmap, phases, decisions |
| [architecture](docs/architecture.md) | firmware structure, profiles and identities, security, LED |
| [protocol](docs/protocol.md) | host-link wire format and messages |
| [firmware](docs/firmware.md) | build/flash, board options, limitations |
| [CLI](docs/cli.md) | commands and key names |
| [testing](docs/testing.md) | test layers, simulator |
| [setup](docs/setup.md) | toolchains |
| [hardware bring-up](docs/hardware-bringup.md) | checklist for real boards and hosts |

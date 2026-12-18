# Architecture

## Repository layout

```
docs/                       this documentation
proto/
  blekbd_proto.py           reference framing implementation and vector generator (uv)
  vectors.txt               shared framing test vectors (C, Rust and Python all check them)
firmware/                   ESP-IDF project (ESP32-C6)
  components/kbd_core/      portable C core, with no ESP-IDF APIs
    include/kbd/proto.h       protocol constants
    include/kbd/frame.h       COBS + CRC framing, stream deframer
    include/kbd/core.h        core state machine + platform interface
  main/                     ESP32 glue
    main.c                    tasks, message queue, platform ops, log forwarding
    ble_hid.c                 NimBLE GAP: advertising/identity, security, events
    hid_gatt.c                HID-over-GATT + Device Information + Battery services
    status_led.c, button.c, store.c
host/                       native build of the core: unit tests + PTY simulator
cli/                        Rust crate: `blekbd` library + CLI binary
tray/                       Rust crate: `blekbd-tray`, the Windows forwarding app (docs/tray.md)
tools/                      setup.sh / env.sh (repo-local toolchains in .sdk/)
```

## Firmware structure

```
           USB Serial/JTAG                     NimBLE host task
                 │                                   │ GAP/GATT callbacks
             rx_task ──┐                             │
                       ▼                             ▼
                 ┌──────────── msg queue (app_msg_t) ──────────┐
 ESP_LOG ─hook─▶ log queue                                     │
                 └──────────────────────┬──────────────────────┘
                                        ▼
                                   core_task  (the only task touching kbd_core_t)
                                        │  kbd_core_rx / _tick / _ble_* / _button
                                        ▼
                              kbd_core (portable C)
                                        │  kbd_platform_t callbacks
        ┌───────────────┬───────────────┼───────────────┬───────────────┐
   USB write      adv/identity     notify reports    NVS blob       WS2812 LED
```

The **core** is single-threaded and does no I/O of its own. Everything it needs goes through
`kbd_platform_t`:

* time
* write bytes
* start/stop advertising with a given identity
* disconnect
* send keyboard/consumer report
* passkey reply
* delete bond
* save state
* LED

The ESP32 build and the simulator differ only in that struct.

## Core state

* **Persisted** (`kbd_persist_t`, one NVS blob):
  * the active profile
  * per profile: bonded flag, host identity address, identity generation, label
  * config: name, pairing method, keepalive, log level, LED level
* **Link state** of the active profile: `IDLE → ADVERTISING|PAIRING → CONNECTED → SECURED →
  READY`, plus `SWITCHING` while a link is being dropped. Each change emits a `LINK` event and
  updates the LED.
* **Keyboard state:** the last report sent, and whether keys are held (for the watchdog).

## Profiles and identities

Each profile `p` advertises from its own static random address:

```
addr(p) = FNV-1a-64(base_mac ‖ "bk" ‖ p ‖ gen[p]) → 48 bits, top two bits set
```

* The address is **stable** across reboots, because it is derived and not stored.
* `gen[p]` increments on unpair or re-pair. The profile then gets a **new identity**, and the
  old host's stale bond points at an address that no longer exists. Without this, the old
  host would keep reconnecting and failing encryption.
* Only the active profile advertises, so switching is **exclusive**:
  1. release keys
  2. disconnect
  3. advertise the new identity
* **Reconnect advertising** of a bonded profile is connectable but not discoverable. The
  bonded host reconnects by itself, and new hosts don't see the keyboard in their lists.
* **Pairing** advertising is general-discoverable, and runs only inside a timed window
  opened by the CLI (`PAIR_START`) or a 3 s press of the BOOT button.

During pairing the device distributes its identity address. That is the connection's own
address, so each bond is tied to its profile's identity. NimBLE loads the hosts' IRKs into
the controller's resolving list, so hosts that use private addresses resolve to their
identity on reconnect.

## Security policy

* **Default pairing: passkey entry.** IO capability is KeyboardOnly with MITM and LE Secure
  Connections. The host shows a 6-digit code and the user types it into the CLI. With
  `pair-method justworks` there is no code, for convenience.
* **No pairing outside the window:**
  * A passkey request is rejected.
  * If a Just Works bond completes anyway, the core deletes it and disconnects.
  * A `REPEAT_PAIRING` from a known host is ignored unless the window is open.
* A bonded host connecting to the *wrong* profile's identity is disconnected. That can't
  normally happen, because identities differ.

## Host link

See [protocol.md](protocol.md). One USB cable carries:

* requests and responses, matched by seq
* events: link, profile, pairing, passkey, LEDs, watchdog
* all firmware logs (`ESP_LOG*` is hooked and forwarded as `LOG` events)

The UART0 console still gets plain-text logs on boards that expose it.

## Status LED

The colour shows the active profile: 1 = blue, 2 = green, 3 = magenta. The pattern shows the
link state:

| state | LED |
|---|---|
| IDLE (no bond on this profile) | steady, half brightness |
| ADVERTISING (waiting for bonded host) | short blip every second |
| PAIRING window open | fast blink (4 Hz) |
| CONNECTED / SECURED | steady, half brightness |
| READY | steady |
| SWITCHING | off |
| key sent | brief white flicker |
| keepalive watchdog fired | red flash |

Brightness is set by the `led-level` config (0 = LED off).

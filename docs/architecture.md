# Architecture

## Repository layout

```
docs/                       this documentation
proto/
  hidwarp_proto.py           reference framing implementation and vector generator (uv)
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
cli/                        Rust crate: `hidwarp` library + CLI binary
tray/                       Rust crate: `hidwarp-tray`, the Windows forwarding app (docs/tray.md)
tray-cpp/                   the same app in C++ (experiment, tray-cpp/README.md)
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
link state. Red only ever means an error and white only an acknowledgement, so neither can
be mistaken for a profile.

| state | LED |
|---|---|
| IDLE (no bond on this profile: nothing to connect to) | dim blip every 3 s |
| ADVERTISING (waiting for the bonded host) | short blip every second |
| PAIRING window open | profile colour pulsing between full and a quarter of the brightness, 2 Hz |
| CONNECTED / SECURED | steady, half brightness |
| READY | steady |
| SWITCHING | off |

One-shot sequences, shown over the pattern:

| event | LED |
|---|---|
| key sent | brief white flicker (40 ms) |
| pairing succeeded | 3 quick white flashes |
| pairing failed or timed out | 3 red blinks |
| BLE stack reset | 3 red blinks |
| keepalive watchdog fired | one 300 ms red flash |

**Errors.** While an error is active, the LED shows two red blinks every 2 s on top of the
normal pattern. Each error is cleared by the next success of what failed, and is reported to
the PC as an `ERROR` event (repeated after `HELLO`, so `hidwarp status` shows it):

| error | raised when | cleared when |
|---|---|---|
| `BLE` | advertising could not start, or the BLE stack reset | advertising is restored (or deliberately stopped), or a host connects |
| `STORAGE` | saving settings or bonds failed | the next save succeeds |

The pattern timing lives in the portable core (`kbd/led.h`, `src/led.c`) and is covered by the
host tests; `status_led.c` only samples it and writes the pixel.

Brightness is set by the `led-level` config. Red and white are scaled by it too.
`led-level 0` turns everything off, including errors (the `ERROR` events still go out).

## Design decisions

| decision | why |
|---|---|
| ESP-IDF v6.0 + NimBLE | Current IDF with C6 support. NimBLE is lighter than Bluedroid and gives direct GATT control. |
| Own HID GATT table (not `esp_hidd`) | Per-connection notify, boot protocol, LED output callbacks, full control. |
| Binary COBS + CRC protocol over USB Serial/JTAG | Self-synchronising, survives ROM boot text, and is checked. Logs travel in-band as `LOG` events, so one cable is enough. |
| The PC sends full HID key state, not characters | Physical keys map one-to-one; the host's layout decides what they type. |
| 3 exclusive profiles, one identity each | Matches multi-device keyboards. Inactive hosts see the keyboard as offline and don't fight over it. Identities are derived (stable across reboots) and rotate on unpair. |
| Pairing only in an explicit window, passkey entry by default | No drive-by pairing: the user types the host's code on the PC. |
| Portable C core + PTY simulator | Most of the logic is tested on the PC without hardware or a radio. |
| Rust CLI and tray app, raw Win32 via `windows-sys` | One native binary each with no runtime; the tray reuses the CLI library (port discovery, request/response, events). |
| Right Ctrl as the host key | Ctrl+Alt+N collides with AltGr. Right Ctrl exists on most keyboards (unlike Pause or Scroll Lock) and is rarely needed alone. It is held back from the host until a chord forms. |
| The hook thread is the mode authority | Mode changes from the menu, the worker and hotkeys go through one ordered channel with the key reports, so a switch cannot overtake a key. |
| Fall back to local whenever keys could be lost | A swallowed key that reaches nobody is the worst failure for a keyboard. |

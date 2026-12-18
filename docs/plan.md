# blekbd plan

**Goal:** use one physical keyboard, attached to a Windows PC, to type on other devices. Those
devices see a normal Bluetooth LE keyboard, and the user switches between them.

```
 physical keyboard ──USB──▶ Windows PC ──USB serial──▶ ESP32-C6 ══BLE HID══▶ host A / B / C
                           (capture app)  (protocol)   (blekbd fw)           (3 profiles)
```

## Phases

### Phase 1: device + test CLI

| item | status |
|---|---|
| Host-link protocol spec ([protocol.md](protocol.md)) with shared test vectors | done |
| Portable firmware core: framing, dispatcher, profile/pairing state machine, keepalive watchdog, LED policy | done, unit-tested on host |
| ESP32-C6 firmware: USB Serial/JTAG transport, NimBLE HID-over-GATT, 3 persistent profiles with independent BLE identities, passkey or Just Works pairing, RGB status LED, BOOT button | **running on hardware** (ESP32-C6FH8 mini): two hosts paired (Just Works and passkey entry), typing, Caps LED, media keys, reboot reconnect and switching between both hosts verified. Pending: more host OSes. See [hardware-bringup.md](hardware-bringup.md) |
| Host simulator: the real core behind a PTY with a scripted BLE host | done |
| `blekbd` CLI in Rust: status, monitor, pair, unpair, select, type, key, media, raw, live, config, ping | done; e2e-tested against the simulator. Runs natively on Windows (overlapped serial I/O, 0.2 ms round trip) |
| Docs: [architecture](architecture.md), [firmware](firmware.md), [CLI](cli.md), [testing](testing.md), [setup](setup.md), [hardware bring-up](hardware-bringup.md) | done |

### Phase 1b: hardware bring-up (needs the board)

Follow [hardware-bringup.md](hardware-bringup.md) and record the results there.

0. **Make sure opening the serial port does not reset the chip**, on Linux and on Windows.
   Each CLI command reopens the port. ✅ both (Windows: 2026-12-18).

1. Flash. Check the USB enumeration (`303A:1001`) and the LED colours.
2. Pair with Windows, Android, macOS/iOS and Linux, using both passkey entry and Just Works.
3. Switch between profiles. Measure reconnect time after switching.
4. Measure latency: CLI key report → host key event.
5. Boot protocol: test in a BIOS/UEFI setup screen, if one is available.

### Phase 2: Windows capture app (this phase)

A software KVM for the keyboard: the PC's own keyboard types into whichever paired BLE
host is selected. Nothing is installed on the hosts.

**Status:** `blekbd-tray` is built in Rust ([tray.md](tray.md)).

| item | status |
|---|---|
| Hook, scan code → HID map, routing engine (key-up follows key-down, RCtrl host key, rollover, media keys) | done, unit-tested |
| Device worker: reconnect, port probing, seq-0 reports, keepalive, SELECT, link tracking, fall back to local | done, tested against an in-process fake device |
| Tray icon and menu, indicator pill and switch banner, pairing dialog, unpair, Start with Windows, release port for the CLI | done |
| Safety: secure desktop, session lock and sleep, elevated foreground window, device or host loss, exit | done. Session lock, Ctrl+Alt+Del and elevated windows still need a manual check |
| Caps Lock mirrored to the PC's keyboard LED | done; needs a check with a host that reports Caps |
| Serial on Windows: overlapped I/O in the library (the synchronous handle cost 88 ms per round trip) | done: 0.2 ms |
| Hardware: forwarding to Android (READY 0.4 s after the hotkey), typing, key overlap, held keys released on exit | ✅ in `--no-block` mode, 2026-12-18. Blocking mode: pending the user's run |

The two open choices in the spec below are settled: **Rust**, and the **Right Ctrl** host key
(tap to toggle, Right Ctrl+1..3 / 0).

* A tray app: a lightweight native exe with no runtime to install. The language is still
  open: Rust (reuses `cli/src/lib.rs`: port discovery, request/response, `keys.rs`) or
  C/C++ with MSVC (reuses `kbd_core/src/frame.c` unchanged).
* **Capture:** a low-level keyboard hook (`WH_KEYBOARD_LL`). It runs in the app's own
  process, so there is no DLL to inject. Raw Input is not an option because it cannot
  block keys. The hook thread runs a message loop. The callback only updates the key
  state, posts it to a worker thread and returns 1; all serial I/O happens on the worker,
  so the callback stays far below `LowLevelHooksTimeout` (Windows removes a slow hook
  without telling the app). The app sends a `KEYBOARD` report on every change, using
  seq 0 for low latency, and a `PING` keepalive while keys are held.
* Map scan codes to HID usages so the host's own layout applies. Text then needs no
  layout conversion; only `type` needs the US-layout table.
* **Modes.** Local: keys go to Windows. Forwarding to profile N: keys go to that BLE host
  and are blocked locally.
* **Hotkeys:** not `Ctrl+Alt+N`, because AltGr is Ctrl+Alt on many layouts. Use a
  dedicated key (Pause, Scroll Lock, Right Ctrl tapped alone) or `Win+Alt+N`; the final
  choice is still open. Hotkeys are never forwarded.
* **Switching while keys are held:** a key that went down on one side also goes up on
  that side. Keys held before the switch get their key-up on Windows, and keys pressed
  while forwarding finish on the host. Modifiers must never stick on either side.
* **Feedback:**
  * Tray icon: grey means local; a number or colour shows the profile. The tooltip shows
    the profile, host name and link state (from `LINK` events).
  * While forwarding, a small always-on-top indicator or screen-edge bar, plus a brief
    notification on each switch, so it is hard to type into the wrong machine.
  * Caps Lock mirrors the host's state from `LEDS` events.
* **Tray menu:** the 3 profiles with link state, Pair, Unpair, Start with Windows, Exit.
  Pair opens a small dialog with a countdown and a box to type the passkey the host
  shows (this replaces `blekbd pair`).
* **Safety:**
  * `RELEASE_ALL` when leaving forwarding mode, on focus loss or secure desktop
    (Ctrl+Alt+Del), and on app exit. The device watchdog covers crashes.
  * If the dongle is unplugged or the BLE link drops, switch back to local and notify;
    never swallow keys silently.
  * Elevated windows (UIPI): a non-elevated hook does not see keys while an admin window
    has focus, so forwarding pauses there unless the app runs elevated or is signed
    with `uiAccess`.
  * Ctrl+Alt+Del and Win+L cannot be captured.

### Phase 3: later

* Concurrent profiles: keep all 3 hosts connected and switch instantly. This needs one
  extended-advertising set per identity and per-connection routing. The core already
  separates the profile from the connection.
* Mouse reports, i.e. an extra report ID.
* Firmware update through the CLI (`idf.py flash` works over the same USB port today).
* Fix the unusual cases: the same host on two profiles, and the bond-store limits (see
  [firmware.md](firmware.md#known-limitations)).

## Decisions

| decision | why |
|---|---|
| ESP-IDF v6.0.3 + NimBLE | Current IDF with C6 support. NimBLE is lighter than Bluedroid and gives direct GATT control. |
| Own HID GATT table (not `esp_hidd`) | Per-connection notify, boot protocol, LED output callbacks, full control. |
| Binary COBS+CRC protocol over USB Serial/JTAG | Self-synchronising, survives ROM boot text, and is checked. Logs travel in-band as `LOG` events, so one cable is enough. |
| PC sends full HID key state, not characters | The phase-2 capture app maps physical keys one-to-one. Layouts are the host's concern. |
| 3 profiles, exclusive, identity per profile | Matches multi-device keyboards. Inactive hosts see the keyboard as offline and don't fight over it. Identities are derived (stable across reboots) and rotate on unpair. |
| Pairing only in an explicit window, passkey entry by default | No drive-by pairing: the user types the host's code in the CLI. |
| Portable C core + PTY simulator | Most of the logic can be tested on Linux without hardware or a radio. |
| Rust CLI | Single native binary on Windows, and the base for the phase-2 app. |
| Tray app in Rust, raw Win32 via `windows-sys` | Reuses the tested library (port discovery, request/response, events). A ~0.5 MB exe with no runtime. Switching to C/C++ or C# stays open if Rust doesn't suit. |
| Right Ctrl as host key | Ctrl+Alt+N collides with AltGr. Right Ctrl exists on most keyboards (unlike Pause or Scroll Lock) and is rarely needed on its own. Holding it back from the host until a chord forms keeps hotkeys off the host. |
| Hook thread is the mode authority | Mode changes from the menu, the worker and hotkeys all go through one ordered channel with the key reports, so a switch cannot overtake a key. |
| Fall back to local whenever keys could be lost | A swallowed key that reaches nobody is the worst failure for a keyboard. |

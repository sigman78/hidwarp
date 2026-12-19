# `hidwarp-tray`: Windows keyboard forwarding

A tray app that turns the PC's own keyboard into a software KVM. Keys go either to Windows
(**local**) or to one of the BLE hosts paired with the HIDWarp device (**forwarding**). Nothing
is installed on the hosts.

## Build and run

```powershell
cd tray
cargo build --release          # -> tray\target\release\hidwarp-tray.exe (one file, ~0.5 MB)
.\target\release\hidwarp-tray.exe --port COM5   # your port; remembered
```

* Needs Rust with the MSVC toolchain, nothing else. No IDF and no Visual Studio developer
  shell: `build.rs` writes the manifest and icon resources itself.
* `--port COMx` is remembered (in `HKCU\Software\hidwarp\tray`), so later starts, including
  *Start with Windows*, use it. Without a saved port the app probes every ESP32 USB
  Serial/JTAG port (`303A:1001`) with a HELLO frame. Use `--port` if another Espressif board
  is attached. `--port auto` forgets the saved port.
* Only one program can hold the port. While the app runs, use **Release port for the CLI**
  in the menu before running `hidwarp` commands, then untick it.

## Using it

| action | what happens |
|---|---|
| tap **Right Ctrl** (alone, < 0.4 s) | toggle local ↔ the last profile |
| hold **Right Ctrl**, press **1** / **2** / **3** | forward to that profile |
| hold **Right Ctrl**, press **0** | local |
| left-click the tray icon | toggle, like tapping Right Ctrl |
| right-click the tray icon | menu |

Hotkeys never reach a host. While forwarding, Right Ctrl is held back until another key
shows it is a normal Ctrl chord (for example Right Ctrl+C). Then the host gets Right Ctrl
followed by the key. While local, Right Ctrl reaches Windows at once, and a lone tap is
harmless there.

Only key presses turn a Right Ctrl press into a chord. A Right Ctrl+click or Right Ctrl+scroll
released within 0.4 s still counts as a tap and toggles. Use Left Ctrl with the mouse.

**Typing right after a switch** is safe. The host needs about 0.4 s to reconnect (up to 8 s).
Keys typed meanwhile are queued and sent in order once it is ready. If it doesn't come, they
are dropped together with the switch.

**Where keys go** is shown three ways:

* **Tray icon:**
  * grey key cap: local
  * filled in the profile colour with its number: forwarding, host ready. The colours match
    the device LED: 1 blue, 2 green, 3 magenta
  * outlined: forwarding, host still connecting
  * grey outline: device not connected
* **Indicator:** a small pill at the top of the active monitor while forwarding
  (`→ Host 2 (laptop)`). It shows `connecting…` until the host is ready, and `CAPS` when the
  host's Caps Lock is on. It is click-through.
* **Banner:** a large banner for about a second on every switch, in the lower part of the
  screen (centred 1/6 of the height above the bottom edge). With **Keep banner while
  forwarding** ticked in the menu, it stays until you return to local. It replaces the
  indicator and shows the same states.

**Keys map by position** (scan code → HID usage). The host's own keyboard layout decides
what a key types, so choose the layout on the host. Media keys (volume, play/pause, next,
previous, mute, browser keys) are sent as consumer-control usages.

**Caps Lock** follows the host. While forwarding, the app toggles Windows' Caps Lock to match
the host's state from `LEDS` events, so the keyboard's LED shows the host's state. The local
state comes back on return to local.

## Menu

* Device line: name, port and firmware, or "Device not connected" (the reason is in the log).
* **Keys stay on Windows**, **1 / 2 / 3** (label, or `not paired`; link state of the active
  profile). Unpaired profiles are greyed out.
* **Pair a host ▸ Profile N…**: opens the pairing dialog (replaces `hidwarp pair`).
  1. Enter an optional name for the host and click **Start**. The app switches to local,
     because you type the passkey on Windows.
  2. On the host, add "HIDWarp" in its Bluetooth settings. A countdown shows how long the
     window stays open.
  3. If the host shows a 6-digit passkey, type it and press Enter (with `pair-method
     justworks` there is none).
  4. The dialog reports the result. Pairing a profile that already has a host replaces it.
* **Unpair ▸ Profile N…**: forgets the host after a confirmation. Also remove "HIDWarp" from
  that host's Bluetooth settings.
* **Release port for the CLI**, **Start with Windows** (`HKCU\…\Run`),
  **Keep banner while forwarding** (off by default; remembered), **Open log**, **Exit**.

## Safety

The rule: **keys are never swallowed when nobody receives them.**

| situation | behaviour |
|---|---|
| leaving a profile (hotkey, menu, exit) | the device releases all keys on that host; their key-ups are swallowed locally |
| keys held when forwarding starts | they finish on Windows (each key-up goes where its key-down went) |
| keys typed while the selected host connects | queued, then replayed in order on READY; dropped if it never becomes ready |
| device unplugged or the port fails | back to local at once, notification, reconnect every 2–5 s |
| host disconnects while forwarding | back to local, notification |
| selected host not READY within 8 s | back to local, notification ("is it on and in range?") |
| profile has no paired host / device not connected | forwarding is refused, notification |
| device reports an error (`ERROR` event: BLE or storage) | notification; the clearing is logged (the device LED shows it as well) |
| Ctrl+Alt+Del, UAC prompt (secure desktop) | keys held on the host are released (polled every 200 ms); forwarding stays on |
| Win+L, session disconnect, sleep | back to local |
| an elevated (admin) window has focus | Windows does not show that window's keys to a non-elevated hook, so they go to the window. Keys held on the host are released and the indicator says so; forwarding resumes when focus leaves |
| the app crashes or is killed | Windows removes the hook (keys are local again). The device watchdog releases held keys after `keepalive-ms` (the app pings while keys are held) |
| hook callback too slow | the callback only maps the key and queues a message; all serial I/O is on another thread |

Ctrl+Alt+Del and Win+L are handled by Windows itself and cannot be forwarded.
Injected input, such as the on-screen keyboard or remote-control tools, always stays local.

## Files and settings

| what | where |
|---|---|
| log | `%LOCALAPPDATA%\hidwarp\tray.log` (rotated at 1 MB; menu → Open log) |
| saved port, last profile, keep banner | `HKCU\Software\hidwarp\tray` (`Port`, `LastProfile`, `KeepBanner`) |
| autostart | `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `hidwarp-tray` |

## Test options

| option | effect |
|---|---|
| `--no-block` | keys are never swallowed: they reach Windows **and** the host. Safe for trying things |
| `--dump` | logs every key event (vk, scan code, flags, mapping, verdict); implies `--no-block`. Use it to check a keyboard's odd keys |
| `--exit` | closes the running instance cleanly (releases keys, restores Caps Lock) |
| `--accept-injected` | treats injected key events (except the app's own) like physical keys, so a script can drive hook → engine → worker with `SendInput`. Combine with `--no-block` |

## How it works

```
 WH_KEYBOARD_LL ─▶ hook thread ──Msg (in order)──▶ worker thread ──USB serial──▶ device
                   scancode.rs                      worker.rs
                   engine.rs: route each key,       owns the Device: reports (seq 0),
                   RCtrl host key, mode authority   PING keepalive, SELECT, RELEASE_ALL,
                        ▲                           link tracking, pairing, Caps mirror
                        │ set_mode / toggle / release      │ UiEvent
                        │                                  ▼
                   UI thread (win/): tray icon, menu, overlay, pairing dialog,
                   secure-desktop / elevation polling, session and power events
```

* **Mode authority:** the hook thread owns the mode. The UI and the worker *ask* for a change
  with a thread message. Every change then reaches the worker through the same channel as
  the key reports, so a mode change can never overtake a key report.
* **Testing:** `engine.rs`, `scancode.rs`, `worker.rs` and `icon.rs` have no Windows code.
  The worker tests run it against an in-process fake device that speaks the real protocol.
  `make test-tray` runs them on any OS.
* **Serial on Windows:** the library uses overlapped I/O (`cli/src/winserial.rs`), so a
  write never waits behind the reader's pending read (0.2 ms round trip).

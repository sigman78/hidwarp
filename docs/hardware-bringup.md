# Hardware bring-up checklist

Results are recorded inline in the **Result** columns.

**Board under test:** an ESP32-C6 "mini" board with USB-C, BOOT and RESET buttons, and one
RGB LED.

* esptool reports **ESP32-C6FH8** (QFN32, rev v0.2, 8 MB embedded flash), base MAC
  `ac:eb:e6:00:4b:d0`.
* The factory demo firmware (ESP-IDF, WS2812 LED strip + GPIO button) is backed up in
  `.sdk/backups/factory-ACEBE6004BD0.bin`, a full 8 MB image. To restore it:
  `esptool -p PORT write-flash 0 .sdk/backups/factory-ACEBE6004BD0.bin`.
* A charge-only USB-C cable does not enumerate at all (no kernel USB event). Use a data
  cable.

## 1. Identify and flash

| step | expected | result |
|---|---|---|
| Plug in, run `lsusb` / Device Manager | `303A:1001` "USB JTAG/serial debug unit" → `/dev/ttyACM*` / `COMx` | ✅ Linux: `/dev/ttyACM0` (2026-12-17) |
| `make flash PORT=…` | flash OK. If not, hold BOOT, tap RESET, release BOOT, retry | ✅ auto-reset worked, no buttons needed |
| After reset, the LED | half-brightness blue (profile 1, idle) | ✅ GPIO8 (blue looks the same in either byte order; see the LED colour row) |
| `blekbd status` | `profile 1 IDLE`, three empty profiles with distinct identities | ✅ auto-detected the port; identities C9:FA:55:8B:A6:5C / C4:FA:5A:73:A5:07 / FF:FA:5F:5B:A3:B2 |
| `blekbd ping -n 100` | low latency | ✅ Linux: min 0.15, avg 0.19, max 0.24 ms. Windows 10: 500 pings, min 0.14, avg 0.21, max 0.30 ms, after the switch to overlapped I/O. With `serialport`'s synchronous handle it was avg 88, max 249 ms |
| **Port open must not reset the chip.** The port is exclusive, so you can't monitor and run commands at once. Instead: `pair 1 -t 40`, then run `status` several times | the pairing window survives and its countdown continues | ✅ Linux: 28 → 27 → 26 s across 3 reopens. ✅ Windows 10 (COM4, 2026-12-18): `monitor` after open shows no `device booted`, and repeated `status` keeps the link state |
| Advertisement from another machine while pairing (`bluetoothctl scan le`) | "blekbd" at profile 1's identity | ✅ `C9:FA:55:8B:A6:5C blekbd`, RSSI −30 dBm |
| `blekbd monitor`, then tap RESET | `device booted` and log lines appear; the CLI resynchronises after the ROM text | |
| LED colour order | profile 2 (READY or IDLE) shows green. Blue can't tell the orders apart; green can. If green shows red, set `BLEKBD_LED_RGB_ORDER` | ✅ this board's LED takes **RGB** order: a GRB green frame showed red, even with timing to the WS2812B datasheet. `BLEKBD_LED_RGB_ORDER=y` is now in `sdkconfig.defaults`; green confirmed (2026-12-18) |
| BOOT short press | profile cycles 1 → 2 → 3; colours blue → green → magenta | ✅ the BOOT button cycles the profiles. Each colour confirmed on its own with `blekbd select` after the RGB-order fix (2026-12-18): 1 blue, 2 green, 3 magenta. Two bugs found and fixed: (1) colours were indistinguishable at the old 1/8 idle brightness; (2) the LED did not repaint on an IDLE → IDLE profile switch, so it only changed after a RESET. The core test now covers that case |
| LED patterns (protocol 1.1) | profile with no bond: dim blip every 3 s; pairing window: profile colour pulsing bright/dim at 2 Hz; window timeout: 3 red blinks | ✅ on profile 3 (2026-12-18): magenta blip every 3 s, bright/dim pulse clearly visible, red blinks clearly distinct from magenta. An earlier colour ↔ white alternation was too bright and was replaced. Not yet seen on the board: white ×3 on pairing success, the watchdog flash, the error overlay (host-tested only) |
| BOOT held 3 s | pairing window opens on the active profile; the LED pulses the profile colour between bright and dim at 2 Hz. **This drops the profile's bond** | |

## 2. Pairing (per host OS)

Run `blekbd pair 1 --label <host>`, add "blekbd" on the host, and type the shown code.

| host | passkey shown? | paired | READY | `type` works | Caps LED event | notes |
|---|---|---|---|---|---|---|
| Windows 11 | | | | | | |
| Android | n/a (paired with Just Works) | ✅ | ✅ | ✅ text, symbols, Enter, Caps Lock, volume keys | ✅ CAPS on/off reported back | The phone connects with a private address; it resolves to its identity `4C:F2:02:A3:22:DB` after bonding. Passkey pairing not tested yet |
| macOS | | | | | | |
| iOS / iPadOS | | | | | | |
| Linux ("cyberdeck") | ✅ passkey entry | ✅ | ✅ | ✅ quit btop, nano: text, all US symbols, Caps Lock, Ctrl+O / Ctrl+X | (not checked) | profile 2, host `CC:BA:97:0C:50:D2` |

Also check:

* **Just Works:** `blekbd config set pair-method justworks`.
* **Pairing outside the window:** pairing must fail.
* **BOOT long press (3 s):** opens the window, LED pulses bright/dim in the profile colour.
* **Advert from this Linux machine:** while pairing, `bluetoothctl scan le` should list "blekbd" with the profile's identity address.

## 3. Switching

| step | expected | result |
|---|---|---|
| Pair host A → profile 1, host B → profile 2 | both bonded | ✅ A = Android `4C:F2:02:A3:22:DB` (Just Works); B = `CC:BA:97:0C:50:D2` (**passkey entry**, code typed in the CLI) |
| `blekbd select 1` / `select 2` | the old host shows "disconnected"; the new host reconnects. Note the time to READY | ✅ Alternating 1/2/1/2: READY in 1.5 s / 0.23 s / 1.1 s / 0.23 s after `select` returned (add about 0.3 s for the command itself). 2 → 1: Android READY in < 0.5 s. **Bug found and fixed:** during SWITCHING, CCCD-teardown events briefly revived the link as READY under the new profile; there is now a regression test |
| Power-cycle the device | the active profile's host reconnects; the bonds survive | ✅ `blekbd reboot` → Android READY 3.5 s later (boot included) |
| `unpair 1` | A can no longer connect (new identity); remove the device on A | |

## 4. Latency and robustness

| step | expected | result |
|---|---|---|
| `blekbd ping -n 200` | sub-ms to a few ms over USB | |
| Long `type` (1000 chars) | no lost or duplicated characters on the host | |
| `blekbd raw 0000040000000000`, then wait | 'a' repeats on the host until the watchdog releases it after 2 s | |
| Boot protocol (BIOS/UEFI setup, if available) | keys work before the OS loads | |

## 5. Windows tray app (`blekbd-tray`)

| step | expected | result |
|---|---|---|
| `--dump --no-block`, Right Ctrl tap | forwards to the last profile; the host reconnects | ✅ Android READY 0.4 s after the tap (profile 1 selected from profile 3) |
| Typing while forwarding | reports reach the host; auto-repeat is left to the host | ✅ digits, two keys overlapping, Backspace held (one down report, host repeats) |
| Exit while a key is held | device releases all keys; Caps Lock restored | ✅ `--exit` with Backspace held: mode → local, RELEASE_ALL |
| Indicator | pill at the top centre in the profile colour | ✅ "→ Host 1 (phone)", blue |
| Blocking mode: Right Ctrl+1/2/0, tap toggle, chords (Right Ctrl+C on the host) | keys only on the selected side; nothing sticks | |
| Caps Lock on the host | the PC keyboard's Caps LED follows the host; restored on return to local | |
| Ctrl+Alt+Del, Win+L, admin window focused | host keys released; local after Win+L; indicator notes the admin window | |
| Unplug the device while forwarding | back to local at once, notification, reconnects after replug | |
| Pair from the tray (passkey) | dialog: countdown → passkey → paired, label stored | |

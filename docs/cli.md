# `hidwarp` CLI

A native command-line tool for Windows, Linux and macOS. It is built from `cli/`:

```bash
cd cli && cargo build --release      # -> cli/target/release/hidwarp(.exe)
```

## Port selection

By default the CLI picks the single serial port with USB VID:PID `303A:1001` (the ESP32
USB Serial/JTAG). To choose a port yourself, use `--port COM5` or `--port /dev/ttyACM0`, or
set `HIDWARP_PORT`. `hidwarp ports` lists USB serial ports (`--all` for every port) and marks candidates with `*`.
Only one program can hold the port at a time (it is opened exclusively).

## Commands

Profiles are numbered **1–3** on the command line.

| command | what it does |
|---|---|
| `flash [FILE] [-y] [--dry-run]` | writes a release's firmware (`.hex`) to the board, also the first time. Needs no ESP-IDF. Keeps pairings and settings. Without FILE it takes the `.hex` next to the program; `--dry-run` writes nothing |
| `status` | device name/firmware, active profile, link state, connected host, host LEDs, active device errors, and a table of all profiles (identity, bonded host, label) |
| `monitor [--duration S]` | streams events and firmware logs with timestamps |
| `pair N [-t SECS] [-l LABEL] [--passkey CODE]` | opens the pairing window on profile N, which also makes it active, and guides you through pairing. When the host shows a 6-digit code, type it at the prompt. Ends when the host is READY |
| `pair-cancel` | closes the pairing window |
| `unpair N\|all` | forgets the host(s) and rotates the identity. Also remove "HIDWarp" from the host's Bluetooth settings |
| `select N` | makes profile N active. The current host is released and disconnected, and N's host reconnects |
| `label N TEXT` | sets a profile label (≤ 16 bytes) |
| `disconnect` | drops the current link. The bonded host reconnects |
| `type TEXT [-d MS] [-w SECS]` | types ASCII text with the US layout. `-w` waits for READY |
| `key CHORD... [--hold MS] [-w SECS]` | presses and releases chords: `key ctrl+alt+t`, `key win+r`, `key enter`, `key shift+f10 0x65` |
| `media NAME` | consumer keys: `playpause next prev stop mute volup voldown brightnessup …` or `0x00e9` |
| `raw HEX16` | sends one raw 8-byte report and leaves it held (the watchdog releases it after `keepalive-ms`) |
| `release` | releases all keys |
| `live` | forwards this terminal's keystrokes to the host; Ctrl+] quits. A test aid: terminals don't report every key |
| `ping [-n N]` | protocol round-trip latency |
| `config` / `config get K` / `config set K V` | `name`, `pair-method` (passkey\|justworks), `keepalive-ms`, `log-level` (none…debug), `led-level` (0–255) |
| `reboot` | restarts the device |

Global options: `-p/--port`, `--timeout-ms`, and `-v` to print firmware log lines during
commands.

## Key names

| kind | names |
|---|---|
| letters, digits | `a`–`z`, `0`–`9` |
| punctuation | `- = [ ] \ ; ' \` , . /`, or by name: `minus`, `comma`, … |
| editing | `enter`, `esc`, `backspace`, `tab`, `space` |
| function | `f1`–`f24` |
| navigation | `insert`, `delete`, `home`, `end`, `pageup`, `pagedown`, `up`, `down`, `left`, `right` |
| locks, system | `capslock`, `numlock`, `scrolllock`, `printscreen`, `pause`, `menu` |
| keypad | `kp0`–`kp9`, `kpenter`, `kpplus`, … |
| raw usage | `0x2c` |

Modifiers: `ctrl`, `shift`, `alt`, `win`/`gui`/`cmd`/`super`, and the right-hand variants
`rctrl`, `rshift`, `ralt`/`altgr`, `rgui`.

## Example session

```text
$ hidwarp pair 1 --label work-pc
Pairing window open on profile 1 for 60 s.
On the host, open Bluetooth settings and add the device "HIDWarp".
  profile 1: PAIRING
  profile 1: CONNECTED host 4C:...
Enter the 6-digit passkey shown on the host (empty = reject): 482913
Bonded.
  profile 1: SECURED host 4C:...
Profile 1 ready: host 4C:... (public).

$ hidwarp type -w 5 "hello from hidwarp"
$ hidwarp select 2
$ hidwarp status
```

## Library

`cli/src/lib.rs` exposes three modules:

* `proto`: framing and message parsing
* `device`: port, request/response, events. Dropping a `Device` stops its reader thread,
  which frees the port. On Windows it uses overlapped I/O (`winserial.rs`), so a write never
  waits behind the reader's pending read.
* `keys`: usage tables, chords and the US layout

The Windows tray app ([tray.md](tray.md)) builds on them.

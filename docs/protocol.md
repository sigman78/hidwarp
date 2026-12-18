# blekbd host link protocol (v1.1)

The protocol carries commands between the **PC** (CLI, later the Windows capture app) and the
**device** (ESP32-C6 firmware) over a byte stream: the C6's native USB Serial/JTAG port (a
CDC-ACM COM port, VID `303A` PID `1001`). Baud rate settings are ignored by that port.

Design goals:

* **Self-synchronising.** Garbage, such as ROM boot text or a half-written frame after a
  reset, is dropped without losing the next valid frame.
* **Checked.** Every frame carries a CRC.
* **Request/response with sequence numbers**, plus unsolicited **events** for logs, link state
  and pairing.
* **Key state, not characters.** The device sends whatever HID report the PC gives it. Text
  and key-name handling, including keyboard layouts, lives on the PC.

Three implementations must agree byte for byte:

* `proto/blekbd_proto.py`, the reference implementation and vector generator
* `firmware/components/kbd_core` in C
* `cli/src/proto` in Rust

All of them are checked against `proto/vectors.txt`.

## 1. Framing

```
wire  :=  COBS(body) 0x00
body  :=  type:u8  seq:u8  payload:0..240 bytes  crc:u16le
```

* **COBS** is Consistent Overhead Byte Stuffing. It removes every `0x00` from the body, so
  `0x00` can mark the end of a frame.
* **crc** is CRC-16/CCITT-FALSE over `type | seq | payload`:
  * poly `0x1021`, init `0xFFFF`, no reflection, xorout `0x0000`
  * check value: `crc("123456789") = 0x29B1`
  * appended little-endian
* The maximum body is 244 bytes, so the largest encoded frame including the delimiter is 246
  bytes.
* **Receiver rules:**
  * Collect bytes until `0x00`.
  * An empty frame (two `0x00` in a row) is ignored. Senders **may** send a leading `0x00` to
    flush a partial frame on the other side. The CLI does this when it opens the port.
  * If the frame is over 246 bytes, fails COBS decoding, has a body under 4 bytes, or has a
    wrong CRC, drop it and count it.
* All multi-byte integers are **little-endian**.
* **str8** is a `u8` length followed by that many UTF-8 bytes, with no NUL.
* BLE addresses are 6 bytes in LSB-first order, as on air. Tools display them MSB-first, as
  `C3:11:22:33:44:55`.

## 2. Message classes

| type range  | direction     | class                                     |
|-------------|---------------|-------------------------------------------|
| `0x01–0x3F` | PC → device   | request                                   |
| `0x81–0xBF` | device → PC   | response: request type `\| 0x80`          |
| `0xC0–0xFF` | device → PC   | event (unsolicited)                       |

**Requests.** The PC picks `seq` in `1..255` and increments it, wrapping from 255 back to 1.
`seq = 0` means *fire and forget*: the device sends no response on success, but still sends an
error response. Use it for high-rate key reports.

**Responses** echo the request's `seq`. Their payload always starts with `status:u8`.

**Events** carry a device-side counter in `seq` that increments mod 256, including 0, so the PC
can detect lost events.

### Status codes

| code | name            | meaning                                                         |
|------|-----------------|-----------------------------------------------------------------|
| 0    | `OK`            |                                                                 |
| 1    | `UNKNOWN_CMD`   | request type not implemented                                    |
| 2    | `BAD_LEN`       | payload length wrong for this request                           |
| 3    | `BAD_ARG`       | argument out of range                                           |
| 4    | `NOT_READY`     | no HID-ready host on the active profile; report not sent        |
| 5    | `BUSY`          | BLE stack out of buffers. Retry later                           |
| 6    | `BAD_STATE`     | command not valid now (e.g. `PASSKEY` with no request pending)  |
| 7    | `STORAGE`       | failed to persist                                               |
| 8    | `INTERNAL`      |                                                                 |

## 3. Requests

| type | name           | request payload                         | response data after `status`           |
|------|----------------|-----------------------------------------|----------------------------------------|
| 0x01 | `HELLO`        | `host_major:u8 host_minor:u8`           | see below                              |
| 0x02 | `PING`         | any bytes (≤ 239)                       | the same bytes                         |
| 0x03 | `STATUS`       | –                                       | see below                              |
| 0x10 | `KEYBOARD`     | `report[8]`: mods, 0, key1..key6        | –                                      |
| 0x11 | `CONSUMER`     | `usage:u16` (0 = released)              | –                                      |
| 0x12 | `RELEASE_ALL`  | –                                       | –                                      |
| 0x20 | `SELECT`       | `profile:u8`                            | –                                      |
| 0x21 | `PAIR_START`   | `profile:u8 timeout_s:u16` (0 = 60 s)   | –                                      |
| 0x22 | `PAIR_CANCEL`  | –                                       | –                                      |
| 0x23 | `PASSKEY`      | `accept:u8 passkey:u32`                 | –                                      |
| 0x24 | `UNPAIR`       | `profile:u8` (`0xFF` = all)             | –                                      |
| 0x25 | `SET_LABEL`    | `profile:u8 label:str8` (≤ 16 bytes)    | –                                      |
| 0x26 | `DISCONNECT`   | –                                       | –                                      |
| 0x30 | `CONFIG_GET`   | `key:u8`                                | `key:u8 value…`                        |
| 0x31 | `CONFIG_SET`   | `key:u8 value…`                         | –                                      |
| 0x3F | `REBOOT`       | –                                       | – (sent before the reset)              |

**HELLO** response: `proto_major:u8 proto_minor:u8 profile_count:u8 fw_version:str8 name:str8`.
If `proto_major` differs from its own, the PC must stop. The device ignores the host version.
It is there only for logging.

**STATUS** response:

```
active:u8 link:u8 pairing_left_s:u16 peer_type:u8 peer[6] proto_mode:u8 leds:u8
profile_count:u8  profile_record × profile_count
```

`peer_*` is the connected host, or zeros. `proto_mode` is `0` for boot or `1` for report, as
the host set it.

**profile_record**: `index:u8 flags:u8 own_addr[6] peer_type:u8 peer[6] label:str8`.
In `flags`, bit 0 = `BONDED` and bit 1 = `ACTIVE`.
`own_addr` is the profile's BLE identity, a static random address.

### Link states (`link`)

| v | name          | meaning                                                                     |
|---|---------------|-----------------------------------------------------------------------------|
| 0 | `IDLE`        | the active profile has no bond and no pairing window: not advertising      |
| 1 | `ADVERTISING` | waiting for the bonded host to reconnect (connectable, not discoverable)   |
| 2 | `PAIRING`     | pairing window open (connectable, general discoverable)                    |
| 3 | `CONNECTED`   | link up, not yet encrypted                                                  |
| 4 | `SECURED`     | encrypted with the bonded or just-paired host                               |
| 5 | `READY`       | secured, and the host has enabled input-report notifications. Keys flow    |
| 6 | `SWITCHING`   | dropping the link to change profile                                         |

### KEYBOARD semantics

The payload is the complete current keyboard state, in standard boot-keyboard report layout:

* the modifier bitmap: `LCtrl LShift LAlt LGui RCtrl RShift RAlt RGui`, bits 0–7
* a reserved byte
* up to 6 key usages from the Keyboard/Keypad page (0x07)

**To type one key**, send the press state, then the release state.

The device sends the report to the active profile's host in whichever protocol mode the host
selected. If the link is not `READY` it answers `NOT_READY` and drops the report.

**`SELECT` / `PAIR_START`** first send an all-released report to the current host. When
selecting a different profile, the device then disconnects. Profile switching is
**exclusive**:

* Each profile has its **own BLE identity** (static random address).
* Only the active profile advertises.
* Other hosts see the keyboard go offline.

**`PAIR_START`** on a profile that already has a bond first removes that bond. It also rotates
the profile's identity, so the previous host cannot reconnect to the new owner. If the host
that pairs is already bonded on a *different* profile, the device moves it here and clears the
other profile, because the BLE bond store is keyed by the host's address.

**`PASSKEY`** replies to a `PASSKEY_REQUEST` event. The device pairs as a *KeyboardOnly* device,
so the host shows a 6-digit code and the user types it in the CLI. With `accept = 0` the device
rejects the pairing.

### Config keys

| key | name           | value                                    | default        |
|-----|----------------|------------------------------------------|----------------|
| 1   | `NAME`         | `str8`, ≤ 24 bytes                       | `blekbd`       |
| 2   | `PAIR_METHOD`  | `u8`: 0 = passkey entry, 1 = Just Works  | 0              |
| 3   | `KEEPALIVE_MS` | `u16`, 0 = disabled                      | 2000           |
| 4   | `LOG_LEVEL`    | `u8`: 0 none, 1 err, 2 warn, 3 info, 4 debug | 3          |
| 5   | `LED_LEVEL`    | `u8`: LED brightness 0–255 (0 = LED off) | 24             |

Config is persisted. `NAME` takes effect the next time advertising starts.

**Keepalive watchdog.** If the last report held any key or modifier down and no valid frame
arrives for `KEEPALIVE_MS`, the device sends all-released reports and emits `WATCHDOG`. This
stops stuck keys when the PC app crashes. A PC that holds keys down must send a frame, such as
`PING`, at least every `KEEPALIVE_MS / 2`.

## 4. Events

| type | name              | payload                                                            |
|------|-------------------|--------------------------------------------------------------------|
| 0xC0 | `LOG`             | `level:u8 text…` (rest of the frame, UTF-8)                        |
| 0xC1 | `BOOT`            | `reset_reason:u8 fw_version:str8`, sent once after start           |
| 0xC2 | `LINK`            | `profile:u8 link:u8 peer_type:u8 peer[6] reason:u8`                |
| 0xC3 | `PROFILE`         | `profile_record`, sent on bond, unbond, label or identity change   |
| 0xC4 | `PASSKEY_REQUEST` | `profile:u8`                                                       |
| 0xC5 | `PAIRING`         | `profile:u8 result:u8 reason:u8`                                   |
| 0xC6 | `LEDS`            | `profile:u8 leds:u8` (host's NumLock=1, CapsLock=2, ScrollLock=4…) |
| 0xC7 | `WATCHDOG`        | – (keys released because the PC went silent)                       |
| 0xC8 | `ERROR`           | `code:u8 active:u8` (since 1.1; active errors are repeated after `HELLO`) |

`PAIRING.result`: 0 = `OPENED`, 1 = `SUCCESS`, 2 = `FAILED`, 3 = `TIMEOUT`, 4 = `CANCELLED`.
`reason` is the BLE security error code, or 0.

`LINK.reason` is the low byte of the HCI disconnect reason, or 0.

`ERROR.code`: 1 = `BLE` (advertising could not start, or the BLE stack reset), 2 = `STORAGE`
(saving settings or bonds failed). `active` is 1 when the error is raised and 0 when it clears.
Right after the `HELLO` response the device sends `ERROR … 1` for every error still active, so
a PC that connects late learns about it.

## 5. Typical flows

**Pairing.** In the diagrams, dev→ marks an event from the device and → marks a response.

```
PC  PAIR_START p=1 t=60          → OK
dev→ LINK p=1 PAIRING;  PAIRING p=1 OPENED
    (user picks "blekbd" in the host's Bluetooth settings; the host shows 123456)
dev→ LINK p=1 CONNECTED;  PASSKEY_REQUEST p=1
PC  PASSKEY accept=1 123456      → OK
dev→ LINK p=1 SECURED;  PROFILE{1 bonded};  PAIRING p=1 SUCCESS
dev→ LINK p=1 READY
```

**Typing "Hi".** Reports below are given as `mods, keys`.

```
PC  KEYBOARD 02 00 0B 00..   (LShift + h)
PC  KEYBOARD 00 00 00 00..   (release)
PC  KEYBOARD 00 00 0C 00..   (i)
PC  KEYBOARD 00 00 00 00..
```

## 6. Versioning

* A new request, event, config key or status code is a **minor** bump.
  * Receivers ignore unknown events.
  * The device answers unknown requests with `UNKNOWN_CMD`.
* A change to existing layouts is a **major** bump.

History: 1.1 added the `ERROR` event.

# Firmware (ESP32-C6)

## Build and flash

```bash
. tools/env.sh                 # repo-local ESP-IDF v6.0.3 (see setup.md)
cd firmware
idf.py build
idf.py -p /dev/ttyACM0 flash   # Windows: -p COM5
```

Or run `make fw` / `make flash PORT=/dev/ttyACM0` from the repo root.

**Flashing uses the same USB Serial/JTAG port** as the protocol. Close any `blekbd` CLI
session first, because only one program can hold the port. If the chip doesn't enter the
bootloader by itself, hold **BOOT**, tap **RESET**, then release BOOT.

`idf.py monitor` is of little use, because the port carries binary frames. Use
`blekbd monitor` instead: it shows the same logs, decoded.

## Board settings (`idf.py menuconfig` → blekbd)

| option | default | notes |
|---|---|---|
| `BLEKBD_LED_GPIO` | 8 | WS2812 data pin. GPIO8 on DevKitC-1/M-1, the "Super Mini" and Waveshare C6-Zero. `-1` = none |
| `BLEKBD_LED_RGB_ORDER` | off (on in `sdkconfig.defaults` for the board under test) | turn on if red and green look swapped; check with green (profile 2), not blue |
| `BLEKBD_BUTTON_GPIO` | 9 | BOOT button. Short press: next profile. Hold 3 s: pair the active profile, which **drops that profile's current bond** |
| `BLEKBD_USB_VID` / `PID` | 0x303A / 0x4B42 | reported in the BLE PnP ID. Choose your own IDs before distributing |

## Notable sdkconfig choices (`sdkconfig.defaults`)

* NimBLE, peripheral role only, 1 connection, SC + legacy SM, NVS-persisted bonds, max 6
  bonds.
* **Console on UART0, secondary console none.** The USB Serial/JTAG port belongs to the
  protocol. Logs reach the PC as `LOG` events.
* `LOG_COLORS` off, because log lines are forwarded as plain text.

## Runtime behaviour

* **Boot:**
  1. load state (NVS blob `blekbd/state`)
  2. wait for the NimBLE sync
  3. emit `BOOT`
  4. advertise the active profile: reconnect mode if it is bonded, otherwise stay idle
* **Encryption:** right after connecting, the device sends a Security Request. After
  encryption it asks for a 7.5–15 ms connection interval with latency 0.
* **Protocol mode:** the HID **boot protocol** is supported (Boot Keyboard Input/Output
  characteristics). Reports go to whichever mode the host selected. Consumer reports are
  dropped in boot mode.
* **LED output:** host LED reports (Caps/Num/Scroll Lock) are forwarded as `LEDS` events.
* **Battery Service:** reports a fixed 100 %, since the board is USB-powered.

## Known limitations

* **One host per profile, one profile per host.** NimBLE's bond store is keyed by the host's
  address. Pairing a host that is already bonded on another profile moves it: the other
  profile is cleared.
* **Re-pairing replaces the old bond.** `PAIR_START` on a bonded profile drops the old bond
  immediately, even if the new pairing is then cancelled.
* **No concurrent connections.** Exclusive switching costs about 1–3 s for the bonded host
  to reconnect. This is to be measured, see [hardware-bringup.md](hardware-bringup.md).
* **Stale bonds on the host side.** After `unpair`, the old host keeps its copy of the bond
  until you remove the device in its Bluetooth settings. It can't reconnect anyway, because
  the identity rotated.
* **No real battery reading.**

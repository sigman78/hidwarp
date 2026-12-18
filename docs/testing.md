# Testing

```bash
make test      # everything below that runs without hardware
```

## Layers

| layer | what | how |
|---|---|---|
| Protocol reference | Python COBS/CRC implementation and self-test, plus `vectors.txt` consistency | `make test-proto` (`uv run proto/blekbd_proto.py check`) |
| C core: framing | CRC check value, COBS round-trip and malformed input, all shared vectors, deframer resync after boot garbage, byte-at-a-time input, corrupted CRC, overlong junk | `host/tests/test_frame.c` |
| C core: state machine | boot, all requests and their error codes, seq-0 semantics, pairing (passkey, failure, timeout, cancel), rejection outside the window, exclusive switching, switch timeout, identity rotation, host moved between profiles, keepalive watchdog, unpair, config validation, log levels and event seq, persistence reload, buttons | `host/tests/test_core.c` against a recording fake platform |
| Rust codec + keys | shared vectors, COBS, deframer, chord parsing, US-layout text, consumer names | `cargo test` (unit + `tests/vectors.rs`) |
| End to end | the **CLI binary** against the **real core** in the simulator, through a PTY, with a scripted BLE host: pair with passkey → type → chords → media → reboot with persisted state → auto-reconnect; select exclusivity and NOT_READY; unpair rotating the identity; watchdog releasing a stuck key; rejected passkey; config and Just Works | `cli/tests/sim_e2e.rs` |
| Firmware build | compiles for esp32c6 with `-Werror` | `make fw` |
| Hardware | pairing and typing with real hosts | manual, [hardware-bringup.md](hardware-bringup.md) |

The C tests build with ASan and UBSan; turn them off with `-DBLEKBD_SANITIZE=OFF`.

## Simulator

`host/build/blekbd_sim` runs the firmware core behind a pseudo-terminal. It prints `PTY
/dev/pts/N`, then one line per platform action (`ADV_START`, `KBD`, `CONSUMER`,
`DISCONNECT`, `PASSKEY`, `DELBOND`, `SAVE`, `LED`, …).

* **Fake host by hand:** type commands on its stdin, e.g. `connect 1 11:22:33:44:55:66`,
  `encrypt 1 11:22:33:44:55:66`, `subscribe 1 1`, `passkey 1`, `leds 1 2`,
  `disconnect 1 19`, `button long`.
* **Scripted host:** `--auto-host` pairs whenever the device is discoverable and reconnects to
  the identity it bonded.
* **Persistence:** `--state FILE` keeps the device state (and the fake host's bond, in
  `FILE.host`) across restarts.

```bash
make sim                                  # terminal 1: prints PTY /dev/pts/N
cli/target/debug/blekbd -p /dev/pts/N pair 1 --passkey 123456   # terminal 2
```

## Not covered here

* Real BLE: radio, NimBLE security, host OS behaviour.
* The USB CDC driver on Windows.
* `blekbd live`, which needs an interactive terminal.

The Windows CLI build is only type-checked (`make cli-win`).

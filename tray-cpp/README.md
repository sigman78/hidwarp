# hidwarp-tray, C++ edition (experiment)

A port of the Rust tray app in [`../tray`](../tray) to C++23 on plain Win32, written to compare
the two. It follows the Rust app feature for feature ([docs/tray.md](../docs/tray.md)) but has
not been run against a device yet.

It shares the settings key (`HKCU\Software\hidwarp\tray`), the single-instance lock and the
window class with the Rust app, so only one of the two runs at a time, and `--exit` closes
either.

## Build

Needs CMake, Ninja and MSVC (x64). `build.cmd` finds MSVC with `vswhere`, or uses `VCVARS`
(the path to `vcvars64.bat`) if set. It builds into `build\` and runs the tests.

```
build.cmd
build\hidwarp-tray.exe --port COM5
```

## Layout

| file | what | Rust counterpart |
|---|---|---|
| `src/scancode.*`, `src/engine.*`, `src/icon.*` | key mapping, routing, icon art | same names |
| `src/proto.*`, `src/device.*`, `src/chan.h` | protocol, request/response, events | `cli/src/proto.rs`, `device.rs` |
| `src/worker.*` | device worker | `worker.rs` |
| `src/win/*` | hook, overlay, pairing dialog, serial port, app | `win/*.rs`, `cli/src/winserial.rs` |
| `tests/` | the Rust suite plus one test, with a 30-line harness | `#[cfg(test)]` modules |
| `tools/mkico.cpp` | writes the exe icon at build time | `build.rs` |

Framing (COBS + CRC) and the protocol constants come unchanged from the firmware's portable C
(`firmware/components/kbd_core`).

## Comparison with the Rust app

Both are formatted by a tool at 110 columns. Comments and blank lines are not counted. Tokens
(words, literals, punctuation) don't depend on layout, so they are the fairer measure.

| | lines Rust | lines C++ | tokens Rust | tokens C++ |
|---|---|---|---|---|
| app (hook, engine, worker, UI) | 2918 | 2066 | 19 238 | 19 527 |
| device layer (protocol, request/response, serial port) | 711 | 506 | 6 567 | 4 698 |
| framing | 123 | 154 (reused firmware C) | 889 | 1 129 |
| tests | 700 | 650 | 8 896 | 7 839 |
| build | 115 | 73 | 1 087 | 1 063 |

* **Size is about even.** The app has the same number of tokens. The C++ has fewer lines
  because `clang-format` keeps short statements on one line, and the Rust spends about 165
  lines importing `windows-sys` items by name.
* **The Rust device layer is larger** because it also serves the CLI.

| | Rust | C++ |
|---|---|---|
| dependencies | `windows-sys`, `serialport`, `anyhow` | none; the queue and the SetupAPI port search are hand-written |
| toolchain | `cargo` finds MSVC by itself | CMake, Ninja and a vcvars shell |
| release exe | 482 KB | 740 KB (static CRT) |
| thread safety | checked by the compiler | by convention: state crosses threads only through queues and thread messages |
| resource leaks | `Drop` closes every handle | needs care: review found an event-handle leak on every failed port open |

**Effort:** the port took a fraction of the Rust app's time, but it started from a working
design whose bugs were already found, so the two are not comparable.

# Development setup

All toolchains live in `.sdk/` inside the repo (gitignored), so nothing is installed
system-wide:

| tool | location | version |
|---|---|---|
| ESP-IDF | `.sdk/esp-idf` | **v6.0.3** (`IDF_VERSION` in `tools/setup.sh`) |
| ESP-IDF tools (RISC-V GCC 15.2, OpenOCD, Python venv, …) | `.sdk/espressif` (`IDF_TOOLS_PATH`) | as pinned by IDF |
| uv | `.sdk/bin/uv` | latest at install time |
| Python for IDF | uv-managed CPython 3.12 in `.sdk/python`, linked as `.sdk/bin/python3` | 3.12 |
| Rust | user's rustup (`~/.cargo`) | stable (1.100 used) |
| CMake, GCC (host tests) | system | CMake ≥ 3.16 |

## Linux

```bash
tools/setup.sh          # ~10 min, ~4 GB: uv, Python, ESP-IDF + esp32c6 tools
. tools/env.sh          # per shell: PATH, IDF_PATH, IDF_TOOLS_PATH, idf.py
make test
make fw
```

The system Python on Ubuntu lacks `venv`/`ensurepip`, which is why IDF gets a uv-managed
Python.

**Serial access.** To open `/dev/ttyACM*` without root, add yourself to `dialout` (Debian or
Ubuntu) or `uucp` (Arch), then log out and back in:

```bash
sudo usermod -aG dialout $USER
```

## Windows (CLI and tray app)

* Install Rust with the MSVC toolchain (the Visual Studio Build Tools provide `link.exe`).
  No developer shell is needed: the tray's `build.rs` writes its resources itself.
* `cd cli && cargo build --release` and `cd tray && cargo build --release`. Run `cargo test`
  in each.
* The ESP32-C6 USB Serial/JTAG uses the built-in Windows CDC driver and shows up as a COM
  port. `hidwarp ports` lists candidates.
* The firmware is not needed for host-side work. For firmware work on Windows, use an
  existing ESP-IDF v6.0.x install (its `export.ps1`, then `idf.py build`) rather than
  `tools/setup.sh`, or build on Linux and flash with `idf.py -p COMx flash`. The project
  pins v6.0.3; building with another 6.0.x release has not been tried.

## Python scripts

Repo scripts carry inline metadata (PEP 723) and run through uv:

```bash
.sdk/bin/uv run proto/hidwarp_proto.py check
```

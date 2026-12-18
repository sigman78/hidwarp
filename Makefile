# HIDWarp top-level tasks. Toolchains come from .sdk/ (see tools/setup.sh, docs/setup.md).
SHELL := /bin/bash
ENV   := . tools/env.sh >/dev/null 2>&1 &&
CARGO := PATH=$$HOME/.cargo/bin:$$PATH cargo
UV    := .sdk/bin/uv
PORT  ?=

.PHONY: help setup sim test host test-host test-cli test-tray test-proto vectors fw flash monitor cli cli-win tray clean

help:
	@echo "make setup       install uv, Python and ESP-IDF into .sdk/"
	@echo "make test        all host-side tests (C core, protocol vectors, CLI + simulator e2e)"
	@echo "make fw          build the ESP32-C6 firmware"
	@echo "make flash       flash firmware (PORT=/dev/ttyACM0 optional)"
	@echo "make monitor     stream device events with the CLI"
	@echo "make cli         build the CLI (release)"
	@echo "make tray        build the Windows tray app (release; on Windows)"
	@echo "make sim         run the simulator (prints its PTY path)"

setup:
	tools/setup.sh

# --- host-side build + tests
host:
	cmake -S host -B host/build -G "Unix Makefiles" >/dev/null
	cmake --build host/build -j

test-host: host
	ctest --test-dir host/build --output-on-failure

test-proto:
	$(UV) run proto/hidwarp_proto.py check

vectors:
	$(UV) run proto/hidwarp_proto.py gen

test-cli: host
	cd cli && HIDWARP_REQUIRE_SIM=1 $(CARGO) test

# tray: key mapping, routing engine, device worker against a fake device (any OS)
test-tray:
	cd tray && $(CARGO) test

test: test-proto test-host test-cli test-tray

sim: host
	host/build/hidwarp_sim --auto-host --state host/build/sim-state.bin

# --- firmware
fw:
	$(ENV) cd firmware && idf.py build

flash:
	$(ENV) cd firmware && idf.py $(if $(PORT),-p $(PORT)) flash

# --- CLI
cli:
	cd cli && $(CARGO) build --release

cli-win:
	cd cli && $(CARGO) check --target x86_64-pc-windows-gnu --all-targets
	cd tray && $(CARGO) check --target x86_64-pc-windows-gnu --all-targets

tray:
	cd tray && $(CARGO) build --release

monitor: cli
	cli/target/release/hidwarp $(if $(PORT),--port $(PORT)) monitor

clean:
	rm -rf host/build firmware/build cli/target tray/target

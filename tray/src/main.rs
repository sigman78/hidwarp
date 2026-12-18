//! blekbd-tray: forwards this PC's keyboard to the BLE host selected on a blekbd device.
//!
//! The platform-independent parts (key mapping, routing engine, device worker, icon art)
//! build and test on any OS; the app itself is Windows-only.
#![cfg_attr(all(windows, not(test)), windows_subsystem = "windows")]

mod engine;
mod icon;
mod log;
mod scancode;
#[cfg(windows)]
mod win;
mod worker;

#[cfg(windows)]
fn main() {
    win::main();
}

#[cfg(not(windows))]
fn main() {
    eprintln!("blekbd-tray runs on Windows only; use the blekbd CLI here.");
    std::process::exit(1);
}

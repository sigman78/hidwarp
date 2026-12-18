//! HIDWarp host library: protocol codec, device connection, key tables.
//! The CLI (src/main.rs) and the Windows tray app (../tray) build on this.

pub mod device;
pub mod keys;
pub mod proto;
#[cfg(windows)]
mod winserial;

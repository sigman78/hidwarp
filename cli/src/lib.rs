//! blekbd host library: protocol codec, device connection, key tables.
//! The CLI (src/main.rs) and the future Windows capture app build on this.

pub mod device;
pub mod keys;
pub mod proto;

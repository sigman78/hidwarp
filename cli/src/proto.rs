//! Host-link framing and message types. Spec: docs/protocol.md.

pub const PROTO_MAJOR: u8 = 1;
pub const PROTO_MINOR: u8 = 1;
pub const MAX_PAYLOAD: usize = 240;
pub const MAX_BODY: usize = 2 + MAX_PAYLOAD + 2;
pub const MAX_WIRE: usize = MAX_BODY + MAX_BODY / 254 + 1 + 1;
pub const RESP_FLAG: u8 = 0x80;

/// Request types.
pub mod req {
    pub const HELLO: u8 = 0x01;
    pub const PING: u8 = 0x02;
    pub const STATUS: u8 = 0x03;
    pub const KEYBOARD: u8 = 0x10;
    pub const CONSUMER: u8 = 0x11;
    pub const RELEASE_ALL: u8 = 0x12;
    pub const SELECT: u8 = 0x20;
    pub const PAIR_START: u8 = 0x21;
    pub const PAIR_CANCEL: u8 = 0x22;
    pub const PASSKEY: u8 = 0x23;
    pub const UNPAIR: u8 = 0x24;
    pub const SET_LABEL: u8 = 0x25;
    pub const DISCONNECT: u8 = 0x26;
    pub const CONFIG_GET: u8 = 0x30;
    pub const CONFIG_SET: u8 = 0x31;
    pub const REBOOT: u8 = 0x3F;
}

/// Event types.
pub mod evt {
    pub const LOG: u8 = 0xC0;
    pub const BOOT: u8 = 0xC1;
    pub const LINK: u8 = 0xC2;
    pub const PROFILE: u8 = 0xC3;
    pub const PASSKEY_REQUEST: u8 = 0xC4;
    pub const PAIRING: u8 = 0xC5;
    pub const LEDS: u8 = 0xC6;
    pub const WATCHDOG: u8 = 0xC7;
    pub const ERROR: u8 = 0xC8; // since 1.1
}

pub mod cfg {
    pub const NAME: u8 = 1;
    pub const PAIR_METHOD: u8 = 2;
    pub const KEEPALIVE_MS: u8 = 3;
    pub const LOG_LEVEL: u8 = 4;
    pub const LED_LEVEL: u8 = 5;
}

pub fn status_name(s: u8) -> &'static str {
    match s {
        0 => "OK",
        1 => "UNKNOWN_CMD",
        2 => "BAD_LEN",
        3 => "BAD_ARG",
        4 => "NOT_READY",
        5 => "BUSY",
        6 => "BAD_STATE",
        7 => "STORAGE",
        8 => "INTERNAL",
        _ => "?",
    }
}

pub const ST_OK: u8 = 0;
pub const ST_NOT_READY: u8 = 4;
pub const ST_BUSY: u8 = 5;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Link {
    Idle,
    Advertising,
    Pairing,
    Connected,
    Secured,
    Ready,
    Switching,
    Unknown(u8),
}

impl From<u8> for Link {
    fn from(v: u8) -> Self {
        match v {
            0 => Link::Idle,
            1 => Link::Advertising,
            2 => Link::Pairing,
            3 => Link::Connected,
            4 => Link::Secured,
            5 => Link::Ready,
            6 => Link::Switching,
            x => Link::Unknown(x),
        }
    }
}

impl std::fmt::Display for Link {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let s = match self {
            Link::Idle => "IDLE",
            Link::Advertising => "ADVERTISING",
            Link::Pairing => "PAIRING",
            Link::Connected => "CONNECTED",
            Link::Secured => "SECURED",
            Link::Ready => "READY",
            Link::Switching => "SWITCHING",
            Link::Unknown(x) => return write!(f, "LINK({x})"),
        };
        f.write_str(s)
    }
}

// ------------------------------------------------------------------ framing

pub fn crc16(data: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        crc ^= (b as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x1021 } else { crc << 1 };
        }
    }
    crc
}

pub fn cobs_encode(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(data.len() + data.len() / 254 + 2);
    let mut code_idx = 0;
    out.push(0);
    let mut code: u8 = 1;
    for &b in data {
        if b == 0 {
            out[code_idx] = code;
            code_idx = out.len();
            out.push(0);
            code = 1;
        } else {
            out.push(b);
            code += 1;
            if code == 0xFF {
                out[code_idx] = code;
                code_idx = out.len();
                out.push(0);
                code = 1;
            }
        }
    }
    out[code_idx] = code;
    out
}

pub fn cobs_decode(data: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(data.len());
    let mut i = 0;
    while i < data.len() {
        let code = data[i] as usize;
        if code == 0 {
            return None;
        }
        i += 1;
        let end = i + code - 1;
        if end > data.len() {
            return None;
        }
        let block = &data[i..end];
        if block.contains(&0) {
            return None;
        }
        out.extend_from_slice(block);
        i = end;
        if code != 0xFF && i < data.len() {
            out.push(0);
        }
    }
    Some(out)
}

/// Encodes a frame including the trailing 0x00 delimiter.
pub fn encode_frame(ty: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    assert!(payload.len() <= MAX_PAYLOAD, "payload too long");
    let mut body = Vec::with_capacity(payload.len() + 4);
    body.push(ty);
    body.push(seq);
    body.extend_from_slice(payload);
    let crc = crc16(&body);
    body.extend_from_slice(&crc.to_le_bytes());
    let mut wire = cobs_encode(&body);
    wire.push(0);
    wire
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    pub ty: u8,
    pub seq: u8,
    pub payload: Vec<u8>,
}

/// Stream deframer: feed bytes, get frames. Invalid frames are counted and dropped.
#[derive(Default)]
pub struct Deframer {
    buf: Vec<u8>,
    overflow: bool,
    pub errors: u32,
}

impl Deframer {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn feed(&mut self, data: &[u8], mut out: impl FnMut(Frame)) {
        for &b in data {
            if b == 0 {
                if self.overflow {
                    self.errors += 1;
                } else if !self.buf.is_empty() {
                    match decode_body(&self.buf) {
                        Some(f) => out(f),
                        None => self.errors += 1,
                    }
                }
                self.buf.clear();
                self.overflow = false;
            } else if !self.overflow {
                if self.buf.len() < MAX_WIRE {
                    self.buf.push(b);
                } else {
                    self.overflow = true;
                }
            }
        }
    }
}

/// Decodes one COBS frame (without delimiter) and checks its CRC.
pub fn decode_body(wire: &[u8]) -> Option<Frame> {
    let body = cobs_decode(wire)?;
    if body.len() < 4 {
        return None;
    }
    let n = body.len();
    let want = u16::from_le_bytes([body[n - 2], body[n - 1]]);
    if crc16(&body[..n - 2]) != want {
        return None;
    }
    Some(Frame { ty: body[0], seq: body[1], payload: body[2..n - 2].to_vec() })
}

// ------------------------------------------------------------------ payload helpers

/// BLE address, LSB-first as on air.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Addr {
    pub kind: u8,
    pub val: [u8; 6],
}

impl Addr {
    pub fn is_zero(&self) -> bool {
        self.val == [0; 6]
    }
}

impl std::fmt::Display for Addr {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let v = &self.val;
        write!(
            f,
            "{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}",
            v[5], v[4], v[3], v[2], v[1], v[0]
        )?;
        if self.kind == 1 { f.write_str(" (random)") } else { f.write_str(" (public)") }
    }
}

/// Little cursor over a payload.
pub struct Rd<'a> {
    b: &'a [u8],
    i: usize,
}

impl<'a> Rd<'a> {
    pub fn new(b: &'a [u8]) -> Self {
        Rd { b, i: 0 }
    }
    pub fn u8(&mut self) -> Option<u8> {
        let v = *self.b.get(self.i)?;
        self.i += 1;
        Some(v)
    }
    pub fn u16(&mut self) -> Option<u16> {
        Some(u16::from_le_bytes([self.u8()?, self.u8()?]))
    }
    pub fn bytes(&mut self, n: usize) -> Option<&'a [u8]> {
        let s = self.b.get(self.i..self.i + n)?;
        self.i += n;
        Some(s)
    }
    pub fn addr6(&mut self, kind: u8) -> Option<Addr> {
        let mut val = [0u8; 6];
        val.copy_from_slice(self.bytes(6)?);
        Some(Addr { kind, val })
    }
    pub fn str8(&mut self) -> Option<String> {
        let n = self.u8()? as usize;
        Some(String::from_utf8_lossy(self.bytes(n)?).into_owned())
    }
    pub fn rest(&mut self) -> &'a [u8] {
        let s = &self.b[self.i.min(self.b.len())..];
        self.i = self.b.len();
        s
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Profile {
    pub index: u8,
    pub bonded: bool,
    pub active: bool,
    pub own: Addr,
    pub peer: Addr,
    pub label: String,
}

impl Profile {
    pub fn parse(r: &mut Rd) -> Option<Profile> {
        let index = r.u8()?;
        let flags = r.u8()?;
        let own = r.addr6(1)?;
        let pt = r.u8()?;
        let peer = r.addr6(pt)?;
        let label = r.str8()?;
        Some(Profile { index, bonded: flags & 1 != 0, active: flags & 2 != 0, own, peer, label })
    }
}

#[derive(Debug, Clone)]
pub struct Hello {
    pub major: u8,
    pub minor: u8,
    pub profiles: u8,
    pub fw: String,
    pub name: String,
}

impl Hello {
    pub fn parse(d: &[u8]) -> Option<Hello> {
        let mut r = Rd::new(d);
        Some(Hello { major: r.u8()?, minor: r.u8()?, profiles: r.u8()?, fw: r.str8()?, name: r.str8()? })
    }
}

#[derive(Debug, Clone)]
pub struct Status {
    pub active: u8,
    pub link: Link,
    pub pairing_left_s: u16,
    pub peer: Addr,
    pub proto_mode: u8,
    pub leds: u8,
    pub profiles: Vec<Profile>,
}

impl Status {
    pub fn parse(d: &[u8]) -> Option<Status> {
        let mut r = Rd::new(d);
        let active = r.u8()?;
        let link = Link::from(r.u8()?);
        let pairing_left_s = r.u16()?;
        let pt = r.u8()?;
        let peer = r.addr6(pt)?;
        let proto_mode = r.u8()?;
        let leds = r.u8()?;
        let n = r.u8()?;
        let profiles = (0..n).map(|_| Profile::parse(&mut r)).collect::<Option<Vec<_>>>()?;
        Some(Status { active, link, pairing_left_s, peer, proto_mode, leds, profiles })
    }
}

#[derive(Debug, Clone)]
pub enum Event {
    Log { level: u8, text: String },
    Boot { reset_reason: u8, fw: String },
    Link { profile: u8, link: Link, peer: Addr, reason: u8 },
    Profile(Profile),
    PasskeyRequest { profile: u8 },
    Pairing { profile: u8, result: u8, reason: u8 },
    Leds { profile: u8, leds: u8 },
    Watchdog,
    /// Error response to a fire-and-forget (seq 0) request. Synthesised by the host side.
    NoWaitError { req: u8, status: u8 },
    /// Device error raised or cleared (ERROR event, protocol 1.1).
    Error { code: u8, active: bool },
    Unknown(Frame),
}

pub const PAIR_OPENED: u8 = 0;
pub const PAIR_SUCCESS: u8 = 1;
pub const PAIR_FAILED: u8 = 2;
pub const PAIR_TIMEOUT: u8 = 3;
pub const PAIR_CANCELLED: u8 = 4;

pub const ERR_BLE: u8 = 1;
pub const ERR_STORAGE: u8 = 2;

pub fn error_name(code: u8) -> &'static str {
    match code {
        ERR_BLE => "BLE (advertising could not start, or the BLE stack reset)",
        ERR_STORAGE => "storage (saving settings or bonds failed)",
        _ => "unknown",
    }
}

impl Event {
    pub fn parse(f: &Frame) -> Event {
        let mut r = Rd::new(&f.payload);
        let ev = match f.ty {
            evt::LOG => r.u8().map(|level| Event::Log {
                level,
                text: String::from_utf8_lossy(r.rest()).into_owned(),
            }),
            evt::BOOT => (|| Some(Event::Boot { reset_reason: r.u8()?, fw: r.str8()? }))(),
            evt::LINK => (|| {
                let profile = r.u8()?;
                let link = Link::from(r.u8()?);
                let pt = r.u8()?;
                let peer = r.addr6(pt)?;
                Some(Event::Link { profile, link, peer, reason: r.u8()? })
            })(),
            evt::PROFILE => Profile::parse(&mut r).map(Event::Profile),
            evt::PASSKEY_REQUEST => r.u8().map(|profile| Event::PasskeyRequest { profile }),
            evt::PAIRING => {
                (|| Some(Event::Pairing { profile: r.u8()?, result: r.u8()?, reason: r.u8()? }))()
            }
            evt::LEDS => (|| Some(Event::Leds { profile: r.u8()?, leds: r.u8()? }))(),
            evt::WATCHDOG => Some(Event::Watchdog),
            evt::ERROR => (|| Some(Event::Error { code: r.u8()?, active: r.u8()? != 0 }))(),
            _ => None,
        };
        ev.unwrap_or_else(|| Event::Unknown(f.clone()))
    }
}

pub fn log_level_name(l: u8) -> &'static str {
    match l {
        1 => "ERROR",
        2 => "WARN",
        3 => "INFO",
        4 => "DEBUG",
        _ => "-",
    }
}

pub fn pairing_result_name(r: u8) -> &'static str {
    match r {
        PAIR_OPENED => "opened",
        PAIR_SUCCESS => "success",
        PAIR_FAILED => "failed",
        PAIR_TIMEOUT => "timed out",
        PAIR_CANCELLED => "cancelled",
        _ => "?",
    }
}

impl std::fmt::Display for Event {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Event::Log { level, text } => write!(f, "[{}] {}", log_level_name(*level), text),
            Event::Boot { reset_reason, fw } => {
                write!(f, "device booted (fw {fw}, reset reason {reset_reason})")
            }
            Event::Link { profile, link, peer, reason } => {
                write!(f, "profile {}: {}", profile + 1, link)?;
                if !peer.is_zero() {
                    write!(f, " host {peer}")?;
                }
                if *reason != 0 {
                    write!(f, " (reason 0x{reason:02x})")?;
                }
                Ok(())
            }
            Event::Profile(p) => write!(
                f,
                "profile {} {}{}",
                p.index + 1,
                if p.bonded { format!("bonded to {}", p.peer) } else { "empty".into() },
                if p.label.is_empty() { String::new() } else { format!(" \"{}\"", p.label) }
            ),
            Event::PasskeyRequest { profile } => {
                write!(f, "profile {}: host asks for the passkey it displays", profile + 1)
            }
            Event::Pairing { profile, result, reason } => {
                write!(f, "profile {}: pairing {}", profile + 1, pairing_result_name(*result))?;
                if *reason != 0 {
                    write!(f, " (reason 0x{reason:02x})")?;
                }
                Ok(())
            }
            Event::Leds { profile, leds } => write!(
                f,
                "profile {}: host LEDs{}{}{}",
                profile + 1,
                if leds & 1 != 0 { " NUM" } else { "" },
                if leds & 2 != 0 { " CAPS" } else { "" },
                if leds & 4 != 0 { " SCROLL" } else { "" }
            ),
            Event::Watchdog => write!(f, "keepalive expired: device released all keys"),
            Event::NoWaitError { req, status } => {
                write!(f, "request 0x{req:02x} (no-wait) failed: {}", status_name(*status))
            }
            Event::Error { code, active: true } => write!(f, "error: {}", error_name(*code)),
            Event::Error { code, active: false } => {
                write!(f, "error cleared: {}", error_name(*code))
            }
            Event::Unknown(fr) => write!(f, "unknown event 0x{:02x} {:02x?}", fr.ty, fr.payload),
        }
    }
}

//! Connection to a blekbd device: request/response matching by seq, event stream.

use std::collections::HashMap;
use std::io::{Read, Write};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use anyhow::{Context, Result, anyhow, bail};

use crate::proto::{self, Deframer, Event, Frame, Hello, Status, req};

/// Espressif USB Serial/JTAG.
pub const USJ_VID: u16 = 0x303A;
pub const USJ_PID: u16 = 0x1001;

pub struct Response {
    pub status: u8,
    pub data: Vec<u8>,
}

impl Response {
    pub fn ok(self) -> Result<Vec<u8>> {
        if self.status == proto::ST_OK {
            Ok(self.data)
        } else {
            Err(DeviceError(self.status).into())
        }
    }
}

/// Non-OK status returned by the device.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DeviceError(pub u8);

impl std::fmt::Display for DeviceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "device returned {}", proto::status_name(self.0))?;
        match self.0 {
            proto::ST_NOT_READY => {
                f.write_str(" (no host connected and ready on the active profile)")
            }
            _ => Ok(()),
        }
    }
}
impl std::error::Error for DeviceError {}

type Pending = Arc<Mutex<HashMap<u8, Sender<Frame>>>>;

pub struct Device {
    writer: Mutex<Box<dyn Write + Send>>,
    pending: Pending,
    events: Receiver<Event>,
    next_seq: Mutex<u8>,
    pub timeout: Duration,
}

/// Lists serial ports, marking likely blekbd devices (Espressif USB Serial/JTAG).
pub fn list_ports() -> Result<Vec<(String, String, bool)>> {
    let ports = serialport::available_ports().context("enumerating serial ports")?;
    Ok(ports
        .into_iter()
        .map(|p| match p.port_type {
            serialport::SerialPortType::UsbPort(u) => {
                let likely = u.vid == USJ_VID && u.pid == USJ_PID;
                let desc = format!(
                    "USB {:04x}:{:04x} {} {}",
                    u.vid,
                    u.pid,
                    u.manufacturer.unwrap_or_default(),
                    u.product.unwrap_or_default()
                );
                (p.port_name, desc.trim_end().to_string(), likely)
            }
            other => (p.port_name, format!("{other:?}"), false),
        })
        .collect())
}

/// Picks the single port that looks like an ESP32 USB Serial/JTAG.
pub fn auto_port() -> Result<String> {
    let cands: Vec<_> = list_ports()?.into_iter().filter(|p| p.2).collect();
    match cands.len() {
        1 => Ok(cands[0].0.clone()),
        0 => bail!("no ESP32 USB Serial/JTAG port found (VID 303A PID 1001); use --port"),
        _ => bail!(
            "several candidate ports: {}; use --port",
            cands.iter().map(|c| c.0.as_str()).collect::<Vec<_>>().join(", ")
        ),
    }
}

impl Device {
    /// Opens the port and performs the HELLO handshake.
    pub fn open(path: &str, timeout: Duration) -> Result<(Device, Hello)> {
        let port = serialport::new(path, 115_200)
            .timeout(Duration::from_millis(50))
            .open()
            .with_context(|| format!("opening {path}"))?;
        // ASSUMPTION (verify on hardware, Linux and Windows): DTR/RTS are left as the OS sets
        // them on open, and that does not reset the ESP32-C6 USB Serial/JTAG (esptool resets
        // it with an RTS-without-DTR sequence). Every CLI command reopens the port, so a reset
        // here would drop the BLE link each time; a BOOT event in `monitor` would reveal it.
        let reader = port.try_clone().context("cloning port")?;
        let dev = Device::from_io(reader, port, timeout);
        let hello = dev.hello()?;
        if hello.major != proto::PROTO_MAJOR {
            bail!(
                "protocol mismatch: device speaks {}.{}, this tool {}.{}",
                hello.major,
                hello.minor,
                proto::PROTO_MAJOR,
                proto::PROTO_MINOR
            );
        }
        Ok((dev, hello))
    }

    /// Builds a device over arbitrary byte streams (used by open() and tests).
    pub fn from_io<R, W>(mut reader: R, writer: W, timeout: Duration) -> Device
    where
        R: Read + Send + 'static,
        W: Write + Send + 'static,
    {
        let pending: Pending = Arc::new(Mutex::new(HashMap::new()));
        let (ev_tx, ev_rx) = mpsc::channel();
        let pend = pending.clone();
        thread::Builder::new()
            .name("blekbd-rx".into())
            .spawn(move || {
                let mut de = Deframer::new();
                let mut buf = [0u8; 512];
                loop {
                    match reader.read(&mut buf) {
                        Ok(0) => break,
                        Ok(n) => de.feed(&buf[..n], |f| dispatch(f, &pend, &ev_tx)),
                        Err(e) if e.kind() == std::io::ErrorKind::TimedOut => continue,
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                        Err(_) => break,
                    }
                }
                // dropping ev_tx and the pending senders wakes everyone up
                pend.lock().unwrap().clear();
            })
            .expect("spawn reader");

        let dev = Device {
            writer: Mutex::new(Box::new(writer)),
            pending,
            events: ev_rx,
            next_seq: Mutex::new(1),
            timeout,
        };
        // flush any partial frame on the device side
        let _ = dev.write_raw(&[0]);
        dev
    }

    fn write_raw(&self, bytes: &[u8]) -> Result<()> {
        let mut w = self.writer.lock().unwrap();
        w.write_all(bytes).context("writing to device")?;
        w.flush().ok();
        Ok(())
    }

    fn alloc_seq(&self) -> u8 {
        let mut s = self.next_seq.lock().unwrap();
        let v = *s;
        *s = if v == 255 { 1 } else { v + 1 };
        v
    }

    /// Sends a request and waits for its response.
    pub fn request(&self, ty: u8, payload: &[u8]) -> Result<Response> {
        let seq = self.alloc_seq();
        let (tx, rx) = mpsc::channel();
        self.pending.lock().unwrap().insert(seq, tx);
        if let Err(e) = self.write_raw(&proto::encode_frame(ty, seq, payload)) {
            self.pending.lock().unwrap().remove(&seq);
            return Err(e);
        }
        let r = rx.recv_timeout(self.timeout);
        self.pending.lock().unwrap().remove(&seq);
        match r {
            Ok(f) => {
                let status = *f.payload.first().ok_or_else(|| anyhow!("empty response"))?;
                Ok(Response { status, data: f.payload[1..].to_vec() })
            }
            Err(RecvTimeoutError::Timeout) => {
                bail!("no response to request 0x{ty:02x} within {:?}", self.timeout)
            }
            Err(RecvTimeoutError::Disconnected) => bail!("device connection closed"),
        }
    }

    /// Request that must succeed; returns response data.
    pub fn call(&self, ty: u8, payload: &[u8]) -> Result<Vec<u8>> {
        self.request(ty, payload)?.ok()
    }

    /// Sends a request with seq 0 (no response on success).
    pub fn send_nowait(&self, ty: u8, payload: &[u8]) -> Result<()> {
        self.write_raw(&proto::encode_frame(ty, 0, payload))
    }

    pub fn hello(&self) -> Result<Hello> {
        let d = self.call(req::HELLO, &[proto::PROTO_MAJOR, proto::PROTO_MINOR])?;
        Hello::parse(&d).ok_or_else(|| anyhow!("malformed HELLO response"))
    }

    pub fn status(&self) -> Result<Status> {
        let d = self.call(req::STATUS, &[])?;
        Status::parse(&d).ok_or_else(|| anyhow!("malformed STATUS response"))
    }

    /// Sends a keyboard report, retrying while the device reports BUSY.
    pub fn keyboard(&self, report: &[u8; 8]) -> Result<()> {
        self.retry_busy(req::KEYBOARD, report)
    }

    pub fn consumer(&self, usage: u16) -> Result<()> {
        self.retry_busy(req::CONSUMER, &usage.to_le_bytes())
    }

    fn retry_busy(&self, ty: u8, payload: &[u8]) -> Result<()> {
        let deadline = Instant::now() + self.timeout;
        loop {
            let r = self.request(ty, payload)?;
            if r.status == proto::ST_BUSY && Instant::now() < deadline {
                thread::sleep(Duration::from_millis(10));
                continue;
            }
            return r.ok().map(|_| ());
        }
    }

    /// Next event, waiting up to `timeout` (None on timeout).
    pub fn next_event(&self, timeout: Duration) -> Result<Option<Event>> {
        match self.events.recv_timeout(timeout) {
            Ok(e) => Ok(Some(e)),
            Err(RecvTimeoutError::Timeout) => Ok(None),
            Err(RecvTimeoutError::Disconnected) => bail!("device connection closed"),
        }
    }

    /// Discards queued events.
    pub fn drain_events(&self) -> Vec<Event> {
        self.events.try_iter().collect()
    }
}

fn dispatch(f: Frame, pending: &Pending, ev_tx: &Sender<Event>) {
    if f.ty >= 0xC0 {
        let _ = ev_tx.send(Event::parse(&f));
    } else if f.ty & proto::RESP_FLAG != 0 {
        if let Some(tx) = pending.lock().unwrap().remove(&f.seq) {
            let _ = tx.send(f);
        } else if f.seq == 0 && f.payload.first().copied().unwrap_or(0) != 0 {
            // error for a fire-and-forget request: surface it as a log line
            let _ = ev_tx.send(Event::Log {
                level: 2,
                text: format!(
                    "request 0x{:02x} (no-wait) failed: {}",
                    f.ty & 0x7F,
                    proto::status_name(f.payload[0])
                ),
            });
        }
    }
}

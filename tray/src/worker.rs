//! Device worker: owns the serial connection and is the only thread that does device I/O.
//!
//! It receives the key reports and mode changes from the hook thread (in order, through one
//! channel) and the commands from the UI. It finds and reconnects to the device, follows the
//! link state of the forwarding target, and asks for local mode whenever keys could otherwise
//! be swallowed without reaching a host (device gone, host gone, profile not paired).
//!
//! Platform services (asking the hook for a mode change, notifying the UI, Caps Lock) go
//! through the [`Host`] trait, so this module is tested on any OS against a fake device.

use std::sync::mpsc::{Receiver, RecvTimeoutError};
use std::time::{Duration, Instant};

use anyhow::{Result, anyhow, bail};
use hidwarp::device::{self, Device};
use hidwarp::proto::{self, Addr, Event, Hello, Link, Status, cfg, req};

use crate::engine::Mode;
use crate::logln;

/// How long a newly selected host may take to become READY before we give up and go local.
pub const READY_GRACE: Duration = Duration::from_secs(8);
const POLL: Duration = Duration::from_millis(20);
const HELLO_TIMEOUT: Duration = Duration::from_millis(700);
const CALL_TIMEOUT: Duration = Duration::from_millis(1500);
/// Reports kept while the selected host connects (each is a full key state, so dropping
/// the oldest on overflow never leaves a key stuck).
const PENDING_MAX: usize = 512;

#[derive(Debug, Clone, PartialEq)]
pub enum Msg {
    // --- from the hook thread, in key order
    Report([u8; 8]),
    Consumer(u16),
    ModeChanged {
        from: Mode,
        to: Mode,
    },
    ReleaseAll,
    // --- from the UI
    Pair {
        profile: u8,
        timeout_s: u16,
        label: Option<String>,
    },
    /// The passkey the host shows, or None to reject.
    Passkey(Option<u32>),
    PairCancel,
    Unpair(u8),
    /// Release the port so other tools (the CLI) can use it, or take it back.
    Pause(bool),
    Quit,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Conn {
    /// Looking for the device; the text says why it is not connected.
    Searching(String),
    Paused,
    Connected {
        port: String,
        fw: String,
        name: String,
    },
}

/// What the UI shows.
#[derive(Debug, Clone)]
pub struct Snapshot {
    pub conn: Conn,
    pub mode: Mode,
    pub status: Option<Status>,
    /// Forwarding, and the target host is READY.
    pub target_ready: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub enum PairEvent {
    Opened { profile: u8, secs: u16 },
    Connected(Addr),
    PasskeyRequest,
    Done { ok: bool, text: String },
}

#[derive(Debug, Clone)]
pub enum UiEvent {
    State(Snapshot),
    Notify { title: String, text: String, warn: bool },
    Pair(PairEvent),
}

/// Platform services the worker needs.
pub trait Host: Send + 'static {
    /// Ask the hook thread to change mode. It answers with `Msg::ModeChanged`.
    fn force_mode(&self, m: Mode);
    fn ui(&self, ev: UiEvent);
    fn caps_lock(&self) -> bool;
    fn set_caps_lock(&self, on: bool);
}

/// Opens a connection: `(device, hello, port name)`.
pub type Opener = Box<dyn FnMut() -> Result<(Device, Hello, String)> + Send>;

/// The real opener: the configured port, or every port that looks like an ESP32 USB
/// Serial/JTAG, probed with HELLO (so a second Espressif board doesn't block us).
pub fn serial_opener(port: Option<String>) -> Opener {
    Box::new(move || {
        let ports = match &port {
            Some(p) => vec![p.clone()],
            None => device::list_ports()?.into_iter().filter(|p| p.2).map(|p| p.0).collect(),
        };
        if ports.is_empty() {
            bail!("no ESP32 USB Serial/JTAG port found");
        }
        let mut errs = Vec::new();
        for p in ports {
            match Device::open(&p, HELLO_TIMEOUT) {
                Ok((mut d, h)) => {
                    d.timeout = CALL_TIMEOUT;
                    return Ok((d, h, p));
                }
                Err(e) => errs.push(format!("{p}: {e:#}")),
            }
        }
        Err(anyhow!(errs.join("; ")))
    })
}

#[derive(Debug, Clone, Copy, PartialEq)]
enum Target {
    None,
    Waiting(Instant),
    Ready,
}

pub struct Worker<H: Host> {
    host: H,
    rx: Receiver<Msg>,
    open: Opener,
    dev: Option<Device>,
    conn: Conn,
    status: Option<Status>,
    mode: Mode,
    target: Target,
    next_connect: Instant,
    failures: u32,
    ping_every: Option<Duration>,
    last_tx: Instant,
    kbd_held: bool,
    consumer_held: bool,
    saved_caps: Option<bool>,
    pair_label: Option<(u8, String)>,
    /// Key reports typed while the selected host is still connecting; replayed on READY.
    pending: Vec<Msg>,
    dirty: bool,
    /// How long a newly selected host may take to become READY.
    pub ready_grace: Duration,
}

impl<H: Host> Worker<H> {
    pub fn new(host: H, rx: Receiver<Msg>, open: Opener) -> Self {
        Worker {
            host,
            rx,
            open,
            dev: None,
            conn: Conn::Searching("starting".into()),
            status: None,
            mode: Mode::Local,
            target: Target::None,
            next_connect: Instant::now(),
            failures: 0,
            ping_every: Some(Duration::from_millis(600)),
            last_tx: Instant::now(),
            kbd_held: false,
            consumer_held: false,
            saved_caps: None,
            pair_label: None,
            pending: Vec::new(),
            dirty: true,
            ready_grace: READY_GRACE,
        }
    }

    pub fn run(mut self) {
        loop {
            if self.dev.is_none() && self.conn != Conn::Paused && Instant::now() >= self.next_connect {
                self.connect();
            }
            match self.rx.recv_timeout(POLL) {
                Ok(Msg::Quit) | Err(RecvTimeoutError::Disconnected) => break,
                Ok(m) => self.handle(m),
                Err(RecvTimeoutError::Timeout) => {}
            }
            self.poll_device();
            self.keepalive();
            self.check_target();
            if self.dirty {
                self.dirty = false;
                self.host.ui(UiEvent::State(self.snapshot()));
            }
        }
        self.shutdown();
    }

    fn snapshot(&self) -> Snapshot {
        Snapshot {
            conn: self.conn.clone(),
            mode: self.mode,
            status: self.status.clone(),
            target_ready: self.target == Target::Ready,
        }
    }

    fn notify(&self, title: &str, text: impl Into<String>, warn: bool) {
        let text = text.into();
        logln!("notify: {title}: {text}");
        self.host.ui(UiEvent::Notify { title: title.into(), text, warn });
    }

    // ------------------------------------------------------------------ connection

    fn connect(&mut self) {
        match (self.open)() {
            Ok((dev, hello, port)) => {
                logln!("connected on {port}: fw {} name {:?}", hello.fw, hello.name);
                self.failures = 0;
                self.conn = Conn::Connected { port, fw: hello.fw, name: hello.name };
                self.ping_every = match dev.call(req::CONFIG_GET, &[cfg::KEEPALIVE_MS]) {
                    Ok(d) if d.len() >= 3 => match u16::from_le_bytes([d[1], d[2]]) {
                        0 => None,
                        ms => Some(Duration::from_millis((ms as u64 / 3).max(50))),
                    },
                    _ => Some(Duration::from_millis(600)),
                };
                self.status = dev.status().ok();
                self.dev = Some(dev);
                self.dirty = true;
            }
            Err(e) => {
                let text = format!("{e:#}");
                if self.conn != Conn::Searching(text.clone()) {
                    logln!("device not available: {text}");
                    self.conn = Conn::Searching(text);
                    self.dirty = true;
                }
                self.failures += 1;
                let wait = if self.failures < 5 { 2 } else { 5 };
                self.next_connect = Instant::now() + Duration::from_secs(wait);
            }
        }
    }

    fn lost(&mut self, why: &str) {
        logln!("device lost: {why}");
        self.dev = None;
        self.status = None;
        self.conn = Conn::Searching(why.into());
        self.next_connect = Instant::now() + Duration::from_millis(500);
        self.kbd_held = false;
        self.consumer_held = false;
        self.pending.clear();
        self.dirty = true;
        if matches!(self.mode, Mode::Forward(_)) {
            self.host.force_mode(Mode::Local);
            self.notify("HIDWarp disconnected", "Keys go to Windows again.", true);
        }
    }

    /// Runs a request; a transport failure (not a device error status) drops the device.
    fn call(&mut self, ty: u8, payload: &[u8]) -> Result<Vec<u8>> {
        let Some(dev) = &self.dev else { bail!("HIDWarp device not connected") };
        match dev.request(ty, payload) {
            Ok(r) => {
                self.last_tx = Instant::now();
                r.ok()
            }
            Err(e) => {
                self.lost(&format!("{e:#}"));
                Err(e)
            }
        }
    }

    fn send_nowait(&mut self, ty: u8, payload: &[u8]) {
        let Some(dev) = &self.dev else { return };
        if let Err(e) = dev.send_nowait(ty, payload) {
            self.lost(&format!("{e:#}"));
        } else {
            self.last_tx = Instant::now();
        }
    }

    fn refresh_status(&mut self) {
        if let Ok(d) = self.call(req::STATUS, &[]) {
            self.status = Status::parse(&d);
            self.dirty = true;
        }
    }

    fn shutdown(&mut self) {
        if self.dev.is_some() {
            let _ = self.call(req::RELEASE_ALL, &[]);
        }
        if let Some(c) = self.saved_caps.take() {
            self.host.set_caps_lock(c);
        }
        self.dev = None;
    }

    // ------------------------------------------------------------------ messages

    fn handle(&mut self, m: Msg) {
        match m {
            Msg::Report(r) => {
                self.kbd_held = r != [0; 8];
                if self.connecting() {
                    self.buffer(m);
                } else {
                    self.send_nowait(req::KEYBOARD, &r);
                }
            }
            Msg::Consumer(u) => {
                self.consumer_held = u != 0;
                if self.connecting() {
                    self.buffer(m);
                } else {
                    self.send_nowait(req::CONSUMER, &u.to_le_bytes());
                }
            }
            Msg::ReleaseAll => self.release_all(),
            Msg::ModeChanged { from, to } => self.mode_changed(from, to),
            Msg::Pair { profile, timeout_s, label } => self.pair(profile, timeout_s, label),
            Msg::Passkey(code) => {
                let mut p = vec![code.is_some() as u8];
                p.extend_from_slice(&code.unwrap_or(0).to_le_bytes());
                if let Err(e) = self.call(req::PASSKEY, &p) {
                    self.pair_done(false, format!("Could not send the passkey: {e:#}"));
                }
            }
            Msg::PairCancel => {
                let _ = self.call(req::PAIR_CANCEL, &[]);
            }
            Msg::Unpair(p) => {
                if self.mode == Mode::Forward(p) {
                    self.host.force_mode(Mode::Local);
                }
                match self.call(req::UNPAIR, &[p]) {
                    Ok(_) => self.notify(
                        "Profile unpaired",
                        format!(
                            "Profile {} is empty. Also remove \"HIDWarp\" from that host's Bluetooth settings.",
                            p + 1
                        ),
                        false,
                    ),
                    Err(e) => self.notify("Unpair failed", format!("{e:#}"), true),
                }
                self.refresh_status();
            }
            Msg::Pause(true) => {
                if matches!(self.mode, Mode::Forward(_)) {
                    self.host.force_mode(Mode::Local);
                }
                if self.dev.is_some() {
                    let _ = self.call(req::RELEASE_ALL, &[]);
                }
                self.dev = None;
                self.status = None;
                self.conn = Conn::Paused;
                self.dirty = true;
                logln!("port released");
            }
            Msg::Pause(false) => {
                if self.conn == Conn::Paused {
                    self.conn = Conn::Searching("resuming".into());
                    self.next_connect = Instant::now();
                    self.failures = 0;
                    self.dirty = true;
                }
            }
            Msg::Quit => {}
        }
    }

    fn connecting(&self) -> bool {
        matches!(self.target, Target::Waiting(_))
    }

    fn buffer(&mut self, m: Msg) {
        if self.pending.len() >= PENDING_MAX {
            self.pending.remove(0);
        }
        self.pending.push(m);
    }

    /// The host is READY: send what was typed while it connected, in order. Acknowledged
    /// requests with BUSY retry, so a burst cannot overrun the device's BLE buffers.
    fn replay_pending(&mut self) {
        let q = std::mem::take(&mut self.pending);
        if q.is_empty() {
            return;
        }
        logln!("replaying {} report(s) typed while the host connected", q.len());
        for m in q {
            let Some(dev) = &self.dev else { return };
            let r = match m {
                Msg::Report(r) => dev.keyboard(&r),
                Msg::Consumer(u) => dev.consumer(u),
                _ => continue,
            };
            self.last_tx = Instant::now();
            if let Err(e) = r {
                if e.downcast_ref::<device::DeviceError>().is_some() {
                    // e.g. the link dropped again: the rest is stale
                    logln!("replay stopped: {e:#}");
                } else {
                    self.lost(&format!("{e:#}"));
                }
                return;
            }
        }
    }

    fn release_all(&mut self) {
        self.kbd_held = false;
        self.consumer_held = false;
        self.pending.clear();
        if self.dev.is_some() {
            let _ = self.call(req::RELEASE_ALL, &[]);
        }
    }

    fn mode_changed(&mut self, from: Mode, to: Mode) {
        logln!("mode {from:?} -> {to:?}");
        self.mode = to;
        self.target = Target::None;
        self.pending.clear();
        self.dirty = true;
        if matches!(from, Mode::Forward(_)) {
            self.release_all();
        }
        let Mode::Forward(p) = to else {
            if let Some(c) = self.saved_caps.take() {
                self.host.set_caps_lock(c);
            }
            return;
        };
        if from == Mode::Local {
            self.saved_caps = Some(self.host.caps_lock());
        }
        if self.dev.is_none() {
            self.host.force_mode(Mode::Local);
            self.notify("Not forwarding", "The HIDWarp device is not connected.", true);
            return;
        }
        let Some(st) = self.status.clone() else {
            self.host.force_mode(Mode::Local);
            self.notify("Not forwarding", "The HIDWarp device did not report its state.", true);
            return;
        };
        if !st.profiles.get(p as usize).is_some_and(|pr| pr.bonded) {
            self.host.force_mode(Mode::Local);
            self.notify(
                "Not forwarding",
                format!("Profile {} has no paired host. Use Pair in the tray menu.", p + 1),
                true,
            );
            return;
        }
        if st.active == p && st.link == Link::Ready {
            self.target = Target::Ready;
            self.mirror_caps(st.leds);
            return;
        }
        self.target = Target::Waiting(Instant::now() + self.ready_grace);
        if st.active != p
            && let Err(e) = self.call(req::SELECT, &[p])
        {
            self.host.force_mode(Mode::Local);
            self.notify("Not forwarding", format!("Could not select profile {}: {e:#}", p + 1), true);
        }
    }

    fn pair(&mut self, profile: u8, timeout_s: u16, label: Option<String>) {
        // the passkey is typed on Windows, so make sure keys stay here
        if matches!(self.mode, Mode::Forward(_)) {
            self.host.force_mode(Mode::Local);
        }
        let mut p = vec![profile];
        p.extend_from_slice(&timeout_s.to_le_bytes());
        match self.call(req::PAIR_START, &p) {
            Ok(_) => {
                self.pair_label = label.filter(|l| !l.is_empty()).map(|l| (profile, l));
                self.host.ui(UiEvent::Pair(PairEvent::Opened { profile, secs: timeout_s }));
            }
            Err(e) => self.pair_done(false, format!("Could not open the pairing window: {e:#}")),
        }
    }

    fn pair_done(&mut self, ok: bool, text: String) {
        self.host.ui(UiEvent::Pair(PairEvent::Done { ok, text }));
    }

    // ------------------------------------------------------------------ device events

    fn poll_device(&mut self) {
        loop {
            let ev = match &self.dev {
                None => return,
                Some(d) => d.next_event(Duration::ZERO),
            };
            match ev {
                Ok(Some(e)) => self.event(e),
                Ok(None) => return,
                Err(e) => return self.lost(&format!("{e:#}")),
            }
        }
    }

    fn event(&mut self, e: Event) {
        if !matches!(e, Event::Log { .. }) {
            logln!("event: {e}");
        }
        match e {
            Event::Log { level, text } => {
                if level <= 2 {
                    logln!("device: [{}] {text}", proto::log_level_name(level));
                }
            }
            Event::Boot { .. } => self.refresh_status(),
            Event::Link { profile, link, peer, .. } => {
                if let Some(st) = &mut self.status {
                    st.active = profile;
                    st.link = link;
                    st.peer = peer;
                    if link != Link::Ready && link != Link::Secured {
                        st.leds = 0;
                    }
                }
                self.dirty = true;
                if link == Link::Connected && !peer.is_zero() {
                    self.host.ui(UiEvent::Pair(PairEvent::Connected(peer)));
                }
                let Mode::Forward(p) = self.mode else { return };
                let ready = profile == p && link == Link::Ready;
                match self.target {
                    Target::Waiting(_) if ready => {
                        self.target = Target::Ready;
                        self.replay_pending();
                        let leds = self.status.as_ref().map_or(0, |s| s.leds);
                        self.mirror_caps(leds);
                    }
                    Target::Ready if !ready => {
                        self.host.force_mode(Mode::Local);
                        self.notify(
                            "Host disconnected",
                            format!("{} is {link}. Keys go to Windows again.", self.profile_name(p)),
                            true,
                        );
                    }
                    _ => {}
                }
            }
            Event::Profile(pr) => {
                if let Some(st) = &mut self.status
                    && let Some(slot) = st.profiles.iter_mut().find(|x| x.index == pr.index)
                {
                    *slot = pr;
                }
                self.dirty = true;
            }
            Event::Leds { profile, leds } => {
                if let Some(st) = &mut self.status {
                    st.leds = leds;
                }
                self.dirty = true;
                if self.mode == Mode::Forward(profile) {
                    self.mirror_caps(leds);
                }
            }
            Event::PasskeyRequest { .. } => self.host.ui(UiEvent::Pair(PairEvent::PasskeyRequest)),
            Event::Pairing { profile, result, reason } => match result {
                proto::PAIR_OPENED => {}
                proto::PAIR_SUCCESS => {
                    if let Some((p, label)) = self.pair_label.take()
                        && p == profile
                    {
                        let mut pl = vec![p, label.len().min(16) as u8];
                        pl.extend_from_slice(&label.as_bytes()[..label.len().min(16)]);
                        let _ = self.call(req::SET_LABEL, &pl);
                    }
                    self.refresh_status();
                    self.pair_done(true, format!("Profile {} is paired.", profile + 1));
                }
                r => {
                    self.pair_label = None;
                    let mut text = format!("Pairing {}", proto::pairing_result_name(r));
                    if reason != 0 {
                        text += &format!(" (reason 0x{reason:02x})");
                    }
                    self.refresh_status();
                    self.pair_done(false, text + ".");
                }
            },
            Event::Watchdog => logln!("device watchdog released keys"),
            Event::Error { code, active: true } => {
                self.notify("HIDWarp device error", proto::error_name(code), true)
            }
            Event::Error { code, active: false } => {
                logln!("device error cleared: {}", proto::error_name(code))
            }
            Event::NoWaitError { .. } | Event::Unknown(_) => {}
        }
    }

    fn profile_name(&self, p: u8) -> String {
        let label = self
            .status
            .as_ref()
            .and_then(|s| s.profiles.get(p as usize))
            .map(|pr| pr.label.clone())
            .unwrap_or_default();
        if label.is_empty() { format!("Host {}", p + 1) } else { format!("Host {} ({label})", p + 1) }
    }

    fn mirror_caps(&mut self, leds: u8) {
        let want = leds & 2 != 0;
        if self.host.caps_lock() != want {
            self.host.set_caps_lock(want);
        }
    }

    // ------------------------------------------------------------------ timers

    fn keepalive(&mut self) {
        let Some(every) = self.ping_every else { return };
        if (self.kbd_held || self.consumer_held) && self.last_tx.elapsed() >= every {
            self.send_nowait(req::PING, &[]);
        }
    }

    fn check_target(&mut self) {
        let Target::Waiting(deadline) = self.target else { return };
        if Instant::now() < deadline {
            return;
        }
        let Mode::Forward(p) = self.mode else { return };
        self.target = Target::None;
        if !self.pending.is_empty() {
            logln!("dropping {} report(s): the host never became ready", self.pending.len());
            self.pending.clear();
        }
        self.host.force_mode(Mode::Local);
        self.notify(
            "Host not reachable",
            format!(
                "{} did not connect within {} s. Is it on and in range? Keys go to Windows again.",
                self.profile_name(p),
                self.ready_grace.as_secs()
            ),
            true,
        );
    }
}

#[cfg(test)]
mod tests;

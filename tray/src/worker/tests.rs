//! Worker tests against an in-process fake device that speaks the real framing.

use std::io::{self, Read, Write};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use hidwarp::device::Device;
use hidwarp::proto::{self, Deframer, encode_frame, evt, req};

use super::*;

// ------------------------------------------------------------------ in-memory pipes

struct PipeReader {
    rx: Receiver<Vec<u8>>,
    buf: Vec<u8>,
}

impl Read for PipeReader {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if self.buf.is_empty() {
            match self.rx.recv_timeout(Duration::from_millis(10)) {
                Ok(b) => self.buf = b,
                Err(mpsc::RecvTimeoutError::Timeout) => {
                    return Err(io::Error::new(io::ErrorKind::TimedOut, "t"));
                }
                Err(mpsc::RecvTimeoutError::Disconnected) => return Ok(0),
            }
        }
        let n = out.len().min(self.buf.len());
        out[..n].copy_from_slice(&self.buf[..n]);
        self.buf.drain(..n);
        Ok(n)
    }
}

struct PipeWriter(Sender<Vec<u8>>);

impl Write for PipeWriter {
    fn write(&mut self, b: &[u8]) -> io::Result<usize> {
        self.0.send(b.to_vec()).map_err(|_| io::Error::new(io::ErrorKind::BrokenPipe, "unplugged"))?;
        Ok(b.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

// ------------------------------------------------------------------ fake device

#[derive(Default)]
struct FakeState {
    plugged: bool,
    active: u8,
    link: u8,
    bonded: [bool; 3],
    /// Hosts that reconnect when their profile is selected.
    present: [bool; 3],
    leds: u8,
    keepalive_ms: u16,
    /// Requests received: (type, seq, payload).
    rx: Vec<(u8, u8, Vec<u8>)>,
    out: Option<Sender<Vec<u8>>>,
    ev_seq: u8,
}

#[derive(Clone)]
struct Fake(Arc<Mutex<FakeState>>);

impl Fake {
    fn new() -> Fake {
        let st = FakeState {
            plugged: true,
            bonded: [true, true, false],
            present: [true, true, false],
            keepalive_ms: 300,
            ..Default::default()
        };
        Fake(Arc::new(Mutex::new(st)))
    }

    fn emit(&self, ty: u8, payload: &[u8]) {
        let mut st = self.0.lock().unwrap();
        let seq = st.ev_seq;
        st.ev_seq = st.ev_seq.wrapping_add(1);
        if let Some(o) = &st.out {
            let _ = o.send(encode_frame(ty, seq, payload));
        }
    }

    fn link(&self, profile: u8, link: u8) {
        {
            let mut st = self.0.lock().unwrap();
            st.active = profile;
            st.link = link;
        }
        self.emit(evt::LINK, &[profile, link, 0, 1, 2, 3, 4, 5, 6, 0]);
    }

    fn unplug(&self) {
        let mut st = self.0.lock().unwrap();
        st.plugged = false;
        st.out = None;
    }

    fn requests(&self, ty: u8) -> Vec<(u8, Vec<u8>)> {
        let st = self.0.lock().unwrap();
        st.rx.iter().filter(|r| r.0 == ty).map(|r| (r.1, r.2.clone())).collect()
    }

    fn status_payload(st: &FakeState) -> Vec<u8> {
        let mut p = vec![st.active, st.link, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, st.leds, 3];
        for i in 0..3u8 {
            let flags = st.bonded[i as usize] as u8 | (((i == st.active) as u8) << 1);
            p.extend_from_slice(&[i, flags, 0xC0 + i, 0, 0, 0, 0, 0xC0, 0, 9, 9, 9, 9, 9, 9]);
            let label = format!("h{}", i + 1);
            p.push(label.len() as u8);
            p.extend_from_slice(label.as_bytes());
        }
        p
    }

    /// Handles one request; returns the response payload (None = no response).
    fn handle(&self, ty: u8, seq: u8, pl: &[u8]) -> Option<Vec<u8>> {
        let mut events: Vec<(u8, u8)> = Vec::new();
        let resp = {
            let mut st = self.0.lock().unwrap();
            st.rx.push((ty, seq, pl.to_vec()));
            match ty {
                req::HELLO => {
                    let mut r = vec![0, 1, 0, 3];
                    for s in ["fake-1", "HIDWarp"] {
                        r.push(s.len() as u8);
                        r.extend_from_slice(s.as_bytes());
                    }
                    Some(r)
                }
                req::STATUS => Some([&[0u8][..], &Fake::status_payload(&st)].concat()),
                req::CONFIG_GET => {
                    let k = st.keepalive_ms.to_le_bytes();
                    Some(vec![0, pl[0], k[0], k[1]])
                }
                req::SELECT => {
                    let p = pl[0];
                    if st.present[p as usize] {
                        events.push((p, 1));
                        events.push((p, 5));
                    } else {
                        events.push((p, 1));
                    }
                    (seq != 0).then(|| vec![0])
                }
                _ => (seq != 0).then(|| vec![0]),
            }
        };
        if let Some(r) = &resp {
            let out = self.0.lock().unwrap().out.clone();
            if let Some(o) = out {
                let _ = o.send(encode_frame(ty | 0x80, seq, r));
            }
        }
        for (p, l) in events {
            self.link(p, l);
        }
        None
    }

    /// An opener that connects to this fake, if plugged in.
    fn opener(&self) -> Opener {
        let fake = self.clone();
        Box::new(move || {
            if !fake.0.lock().unwrap().plugged {
                anyhow::bail!("not plugged");
            }
            let (to_dev, dev_rx) = mpsc::channel::<Vec<u8>>();
            let (to_host, host_rx) = mpsc::channel::<Vec<u8>>();
            fake.0.lock().unwrap().out = Some(to_host);
            let f2 = fake.clone();
            thread::spawn(move || {
                let mut de = Deframer::new();
                while let Ok(b) = dev_rx.recv() {
                    let mut frames = Vec::new();
                    de.feed(&b, |f| frames.push(f));
                    for f in frames {
                        f2.handle(f.ty, f.seq, &f.payload);
                    }
                }
            });
            let reader = PipeReader { rx: host_rx, buf: Vec::new() };
            let dev = Device::from_io(reader, PipeWriter(to_dev), Duration::from_millis(500));
            let hello = dev.hello()?;
            Ok((dev, hello, "FAKE".into()))
        })
    }
}

// ------------------------------------------------------------------ test host

/// Plays the hook thread (mode authority) and the UI.
#[derive(Clone)]
struct TestHost {
    to_worker: Sender<Msg>,
    mode: Arc<Mutex<Mode>>,
    caps: Arc<Mutex<bool>>,
    ui: Arc<Mutex<Vec<UiEvent>>>,
}

impl Host for TestHost {
    fn force_mode(&self, m: Mode) {
        let mut cur = self.mode.lock().unwrap();
        if *cur != m {
            let _ = self.to_worker.send(Msg::ModeChanged { from: *cur, to: m });
            *cur = m;
        }
    }
    fn ui(&self, ev: UiEvent) {
        self.ui.lock().unwrap().push(ev);
    }
    fn caps_lock(&self) -> bool {
        *self.caps.lock().unwrap()
    }
    fn set_caps_lock(&self, on: bool) {
        *self.caps.lock().unwrap() = on;
    }
}

struct Rig {
    fake: Fake,
    host: TestHost,
    tx: Sender<Msg>,
    worker: Option<thread::JoinHandle<()>>,
}

impl Rig {
    fn new(grace: Duration) -> Rig {
        let fake = Fake::new();
        let (tx, rx) = mpsc::channel();
        let host = TestHost {
            to_worker: tx.clone(),
            mode: Arc::new(Mutex::new(Mode::Local)),
            caps: Arc::new(Mutex::new(false)),
            ui: Arc::new(Mutex::new(Vec::new())),
        };
        let mut w = Worker::new(host.clone(), rx, fake.opener());
        w.ready_grace = grace;
        let worker = Some(thread::spawn(move || w.run()));
        let r = Rig { fake, host, tx, worker };
        r.wait("connected", || r.snapshot().is_some_and(|s| matches!(s.conn, Conn::Connected { .. })));
        r
    }

    /// What the user does with a hotkey: the engine changes mode and tells the worker.
    fn set_mode(&self, m: Mode) {
        self.host.force_mode(m);
    }

    fn mode(&self) -> Mode {
        *self.host.mode.lock().unwrap()
    }

    fn snapshot(&self) -> Option<Snapshot> {
        self.host.ui.lock().unwrap().iter().rev().find_map(|e| match e {
            UiEvent::State(s) => Some(s.clone()),
            _ => None,
        })
    }

    fn notes(&self) -> Vec<String> {
        self.host
            .ui
            .lock()
            .unwrap()
            .iter()
            .filter_map(|e| match e {
                UiEvent::Notify { title, .. } => Some(title.clone()),
                _ => None,
            })
            .collect()
    }

    fn pair_events(&self) -> Vec<PairEvent> {
        self.host
            .ui
            .lock()
            .unwrap()
            .iter()
            .filter_map(|e| match e {
                UiEvent::Pair(p) => Some(p.clone()),
                _ => None,
            })
            .collect()
    }

    fn wait(&self, what: &str, mut cond: impl FnMut() -> bool) {
        let t0 = Instant::now();
        while !cond() {
            assert!(t0.elapsed() < Duration::from_secs(5), "timed out waiting for {what}");
            thread::sleep(Duration::from_millis(5));
        }
    }
}

impl Drop for Rig {
    fn drop(&mut self) {
        let _ = self.tx.send(Msg::Quit);
        if let Some(w) = self.worker.take() {
            let _ = w.join();
        }
    }
}

// ------------------------------------------------------------------ tests

#[test]
fn forwarding_selects_profile_and_streams_reports_with_keepalive() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(1));
    r.wait("SELECT 2", || r.fake.requests(req::SELECT).iter().any(|p| p.1 == vec![1]));
    r.wait("target ready", || r.snapshot().is_some_and(|s| s.target_ready));

    let rep = [2, 0, 4, 0, 0, 0, 0, 0];
    r.tx.send(Msg::Report(rep)).unwrap();
    r.wait("report", || r.fake.requests(req::KEYBOARD).contains(&(0, rep.to_vec())));
    // keepalive 300 ms -> a PING at least every 100 ms while a key is held
    r.wait("pings", || r.fake.requests(req::PING).len() >= 3);
    r.tx.send(Msg::Report([0; 8])).unwrap();
    thread::sleep(Duration::from_millis(50));
    let n = r.fake.requests(req::PING).len();
    thread::sleep(Duration::from_millis(300));
    assert_eq!(r.fake.requests(req::PING).len(), n, "no pings once released");
    assert_eq!(r.mode(), Mode::Forward(1));
}

#[test]
fn host_link_drop_goes_local_and_releases() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(1));
    r.wait("ready", || r.snapshot().is_some_and(|s| s.target_ready));
    r.tx.send(Msg::Report([0, 0, 4, 0, 0, 0, 0, 0])).unwrap();
    r.fake.link(1, 1); // host went away: ADVERTISING
    r.wait("local", || r.mode() == Mode::Local);
    r.wait("release", || !r.fake.requests(req::RELEASE_ALL).is_empty());
    r.wait("notified", || r.notes().contains(&"Host disconnected".to_string()));
}

#[test]
fn unpaired_profile_is_refused() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(2));
    r.wait("local", || r.mode() == Mode::Local);
    assert!(r.fake.requests(req::SELECT).is_empty());
    r.wait("notified", || r.notes().contains(&"Not forwarding".to_string()));
}

#[test]
fn absent_host_times_out_to_local() {
    let r = Rig::new(Duration::from_millis(200));
    r.fake.0.lock().unwrap().present[1] = false;
    r.set_mode(Mode::Forward(1));
    r.wait("local", || r.mode() == Mode::Local);
    r.wait("notified", || r.notes().contains(&"Host not reachable".to_string()));
}

#[test]
fn unplug_goes_local_then_reconnects() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(1));
    r.wait("ready", || r.snapshot().is_some_and(|s| s.target_ready));
    r.fake.unplug();
    r.tx.send(Msg::Report([0, 0, 4, 0, 0, 0, 0, 0])).unwrap();
    r.wait("local", || r.mode() == Mode::Local);
    r.wait("notified", || r.notes().contains(&"HIDWarp disconnected".to_string()));
    r.wait("searching", || r.snapshot().is_some_and(|s| matches!(s.conn, Conn::Searching(_))));
    r.fake.0.lock().unwrap().plugged = true;
    r.wait("reconnected", || r.snapshot().is_some_and(|s| matches!(s.conn, Conn::Connected { .. })));
}

#[test]
fn forwarding_without_device_is_refused() {
    let r = Rig::new(Duration::from_secs(5));
    r.tx.send(Msg::Pause(true)).unwrap();
    r.wait("paused", || r.snapshot().is_some_and(|s| s.conn == Conn::Paused));
    r.set_mode(Mode::Forward(0));
    r.wait("local", || r.mode() == Mode::Local);
    r.tx.send(Msg::Pause(false)).unwrap();
    r.wait("reconnected", || r.snapshot().is_some_and(|s| matches!(s.conn, Conn::Connected { .. })));
}

#[test]
fn caps_lock_mirrors_host_and_is_restored() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(1));
    r.wait("ready", || r.snapshot().is_some_and(|s| s.target_ready));
    r.fake.emit(evt::LEDS, &[1, 2]);
    r.wait("caps on", || *r.host.caps.lock().unwrap());
    r.fake.emit(evt::LEDS, &[0, 2]); // another profile's LEDs are ignored
    r.fake.emit(evt::LEDS, &[1, 0]);
    r.wait("caps off", || !*r.host.caps.lock().unwrap());
    r.fake.emit(evt::LEDS, &[1, 2]);
    r.wait("caps on", || *r.host.caps.lock().unwrap());
    r.set_mode(Mode::Local);
    r.wait("restored", || !*r.host.caps.lock().unwrap());
}

#[test]
fn pairing_flow_goes_local_sends_passkey_and_label() {
    let r = Rig::new(Duration::from_secs(5));
    r.set_mode(Mode::Forward(0)); // already active: no SELECT, wait for its host
    thread::sleep(Duration::from_millis(50));
    assert!(r.fake.requests(req::SELECT).is_empty());
    r.fake.link(0, 5);
    r.wait("ready", || r.snapshot().is_some_and(|s| s.target_ready));
    r.tx.send(Msg::Pair { profile: 2, timeout_s: 60, label: Some("laptop".into()) }).unwrap();
    r.wait("local", || r.mode() == Mode::Local);
    r.wait("PAIR_START", || r.fake.requests(req::PAIR_START).iter().any(|p| p.1 == vec![2, 60, 0]));
    r.fake.emit(evt::PASSKEY_REQUEST, &[2]);
    r.wait("passkey ui", || r.pair_events().contains(&PairEvent::PasskeyRequest));
    r.tx.send(Msg::Passkey(Some(123456))).unwrap();
    let pk = [&[1u8][..], &123456u32.to_le_bytes()].concat();
    r.wait("PASSKEY", || r.fake.requests(req::PASSKEY).iter().any(|p| p.1 == pk));
    r.fake.emit(evt::PAIRING, &[2, proto::PAIR_SUCCESS, 0]);
    r.wait("label", || {
        r.fake.requests(req::SET_LABEL).iter().any(|p| p.1 == [&[2u8, 6][..], b"laptop"].concat())
    });
    r.wait("done", || r.pair_events().iter().any(|e| matches!(e, PairEvent::Done { ok: true, .. })));
}

#[test]
fn keys_typed_while_connecting_are_replayed_in_order() {
    let r = Rig::new(Duration::from_secs(5));
    r.fake.0.lock().unwrap().present[1] = false; // the host takes a while
    r.set_mode(Mode::Forward(1));
    r.wait("SELECT", || r.fake.requests(req::SELECT).iter().any(|p| p.1 == vec![1]));
    let a = [0, 0, 4, 0, 0, 0, 0, 0];
    let b = [0, 0, 5, 0, 0, 0, 0, 0];
    for rep in [a, [0; 8], b, [0; 8]] {
        r.tx.send(Msg::Report(rep)).unwrap();
    }
    thread::sleep(Duration::from_millis(100));
    assert!(r.fake.requests(req::KEYBOARD).is_empty(), "held back while connecting");
    r.fake.link(1, 5); // READY
    r.wait("replayed", || r.fake.requests(req::KEYBOARD).len() == 4);
    let got: Vec<Vec<u8>> = r
        .fake
        .requests(req::KEYBOARD)
        .into_iter()
        .map(|(seq, p)| {
            assert_ne!(seq, 0, "replay uses acknowledged requests");
            p
        })
        .collect();
    assert_eq!(got, vec![a.to_vec(), vec![0; 8], b.to_vec(), vec![0; 8]]);
    // later keys go straight out again
    r.tx.send(Msg::Report(a)).unwrap();
    r.wait("live", || r.fake.requests(req::KEYBOARD).iter().any(|(seq, _)| *seq == 0));
}

#[test]
fn keys_typed_for_a_host_that_never_comes_are_dropped() {
    let r = Rig::new(Duration::from_millis(200));
    r.fake.0.lock().unwrap().present[1] = false;
    r.set_mode(Mode::Forward(1));
    r.tx.send(Msg::Report([0, 0, 4, 0, 0, 0, 0, 0])).unwrap();
    r.wait("local", || r.mode() == Mode::Local);
    r.fake.link(1, 5); // too late
    thread::sleep(Duration::from_millis(100));
    assert!(r.fake.requests(req::KEYBOARD).is_empty());
}

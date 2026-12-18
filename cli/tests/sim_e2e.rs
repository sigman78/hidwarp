//! End-to-end: the CLI binary against the firmware core running in the host simulator
//! (host/build/hidwarp_sim) behind a pseudo-terminal, with the simulator's scripted host.
//! Build the simulator first (`make host`), or set HIDWARP_SIM. Skipped when it is missing
//! unless HIDWARP_REQUIRE_SIM=1.
#![cfg(unix)]

use std::io::{BufRead, BufReader, Write};
use std::path::PathBuf;
use std::process::{Child, Command, Output, Stdio};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

struct Sim {
    child: Child,
    pty: String,
    lines: Arc<Mutex<Vec<String>>>,
}

impl Drop for Sim {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn sim_path() -> Option<PathBuf> {
    let p = std::env::var_os("HIDWARP_SIM").map(PathBuf::from).unwrap_or_else(|| {
        PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../host/build/hidwarp_sim"))
    });
    if p.exists() {
        Some(p)
    } else if std::env::var_os("HIDWARP_REQUIRE_SIM").is_some() {
        panic!("simulator not found at {}", p.display());
    } else {
        eprintln!("SKIP: simulator not built ({}); run `make host`", p.display());
        None
    }
}

fn start_sim(state: &std::path::Path) -> Option<Sim> {
    let mut child = Command::new(sim_path()?)
        .args(["--auto-host", "--state"])
        .arg(state)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .expect("spawn simulator");
    let mut out = BufReader::new(child.stdout.take().unwrap());
    let mut first = String::new();
    out.read_line(&mut first).unwrap();
    let pty = first.trim().strip_prefix("PTY ").expect("PTY line").to_string();
    let lines = Arc::new(Mutex::new(Vec::new()));
    let l2 = lines.clone();
    thread::spawn(move || {
        for line in out.lines().map_while(Result::ok) {
            l2.lock().unwrap().push(line);
        }
    });
    Some(Sim { child, pty, lines })
}

impl Sim {
    fn cli(&self, args: &[&str]) -> Output {
        let out = Command::new(env!("CARGO_BIN_EXE_hidwarp"))
            .arg("--port")
            .arg(&self.pty)
            .args(args)
            .stdin(Stdio::null())
            .output()
            .expect("run cli");
        eprintln!(
            "$ hidwarp {}\n{}{}",
            args.join(" "),
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        out
    }

    fn ok(&self, args: &[&str]) -> String {
        let out = self.cli(args);
        assert!(out.status.success(), "hidwarp {args:?} failed");
        String::from_utf8_lossy(&out.stdout).into_owned()
    }

    /// Sends a fake BLE host command to the simulator's stdin.
    fn send(&mut self, cmd: &str) {
        let stdin = self.child.stdin.as_mut().expect("sim stdin");
        writeln!(stdin, "{cmd}").unwrap();
        stdin.flush().unwrap();
        thread::sleep(Duration::from_millis(100));
    }

    fn lines_matching(&self, prefix: &str) -> Vec<String> {
        self.lines.lock().unwrap().iter().filter(|l| l.starts_with(prefix)).cloned().collect()
    }

    fn clear(&self) {
        self.lines.lock().unwrap().clear();
    }

    fn wait_line(&self, prefix: &str, timeout: Duration) -> bool {
        let end = Instant::now() + timeout;
        while Instant::now() < end {
            if !self.lines_matching(prefix).is_empty() {
                return true;
            }
            thread::sleep(Duration::from_millis(20));
        }
        false
    }
}

fn tmp_state(name: &str) -> PathBuf {
    let p = std::env::temp_dir().join(format!("hidwarp-e2e-{}-{name}.bin", std::process::id()));
    let _ = std::fs::remove_file(&p);
    let _ = std::fs::remove_file(p.with_extension("bin.host"));
    p
}

fn cleanup(state: &std::path::Path) {
    let _ = std::fs::remove_file(state);
    let _ = std::fs::remove_file(state.with_extension("bin.host"));
}

#[test]
fn pair_type_and_persist() {
    let state = tmp_state("pair");
    let Some(sim) = start_sim(&state) else { return };

    let st = sim.ok(&["status"]);
    assert!(st.contains("profile 1  IDLE"), "{st}");

    let out = sim.ok(&["pair", "2", "--label", "laptop", "--passkey", "123456"]);
    assert!(out.contains("Profile 2 ready"), "{out}");
    assert_eq!(sim.lines_matching("PASSKEY"), vec!["PASSKEY conn=1 accept=1 pk=123456"]);

    sim.clear();
    sim.ok(&["type", "Hi!"]);
    let kbd = sim.lines_matching("KBD");
    assert_eq!(
        kbd,
        vec![
            "KBD conn=1 02000b0000000000",
            "KBD conn=1 0000000000000000",
            "KBD conn=1 00000c0000000000",
            "KBD conn=1 0000000000000000",
            "KBD conn=1 02001e0000000000",
            "KBD conn=1 0000000000000000",
        ]
    );

    sim.clear();
    sim.ok(&["key", "ctrl+alt+delete", "f5"]);
    assert_eq!(
        sim.lines_matching("KBD"),
        vec![
            "KBD conn=1 05004c0000000000",
            "KBD conn=1 0000000000000000",
            "KBD conn=1 00003e0000000000",
            "KBD conn=1 0000000000000000",
        ]
    );
    sim.ok(&["media", "mute"]);
    assert_eq!(sim.lines_matching("CONSUMER"), vec!["CONSUMER conn=1 usage=00e2", "CONSUMER conn=1 usage=0000"]);

    let st = sim.ok(&["status"]);
    assert!(st.contains("profile 2  READY"), "{st}");
    assert!(st.contains("bonded") && st.contains("laptop"), "{st}");

    // reboot: state survives, the bonded host reconnects by itself
    drop(sim);
    let sim = start_sim(&state).unwrap();
    let st = sim.ok(&["status"]);
    assert!(st.contains("laptop"), "{st}");
    sim.ok(&["type", "--wait", "3", "ok"]);
    assert_eq!(sim.lines_matching("KBD").len(), 4);
    cleanup(&state);
}

#[test]
fn select_is_exclusive_and_unpair_rotates_identity() {
    let state = tmp_state("select");
    let Some(sim) = start_sim(&state) else { return };
    sim.ok(&["pair", "1", "--passkey", "1"]);
    let before = sim.ok(&["status"]);

    // profile 3 has no host: typing must fail with NOT_READY
    sim.ok(&["select", "3"]);
    assert!(sim.wait_line("DISCONNECT conn=1", Duration::from_secs(1)));
    let out = sim.cli(&["type", "x"]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stderr).contains("not READY"));

    // back to profile 1: the bonded host reconnects to profile 1's identity
    sim.clear();
    sim.ok(&["select", "1"]);
    sim.ok(&["type", "--wait", "3", "a"]);
    assert_eq!(sim.lines_matching("KBD conn=2"), vec!["KBD conn=2 0000040000000000", "KBD conn=2 0000000000000000"]);

    // unpair: bond deleted, new identity, host can no longer reconnect
    sim.ok(&["unpair", "1"]);
    assert!(sim.wait_line("DELBOND 11:22:33:44:55:66", Duration::from_secs(1)));
    let mut after = String::new();
    for _ in 0..50 {
        after = sim.ok(&["status"]);
        if after.contains("profile 1  IDLE") {
            break;
        }
        thread::sleep(Duration::from_millis(20));
    }
    let ident = |s: &str| s.lines().find(|l| l.starts_with("* 1")).unwrap().split_whitespace().nth(3).unwrap().to_string();
    assert_ne!(ident(&before), ident(&after));
    assert!(after.contains("profile 1  IDLE"), "{after}");
    cleanup(&state);
}

#[test]
fn watchdog_releases_stuck_keys() {
    let state = tmp_state("wd");
    let Some(sim) = start_sim(&state) else { return };
    sim.ok(&["pair", "1", "--passkey", "1"]);
    sim.ok(&["config", "set", "keepalive-ms", "300"]);
    sim.clear();
    sim.ok(&["raw", "0000040000000000"]); // 'a' held, then the CLI exits
    let out = sim.ok(&["monitor", "--duration", "1"]);
    assert!(out.contains("keepalive expired"), "{out}");
    assert_eq!(sim.lines_matching("KBD"), vec!["KBD conn=1 0000040000000000", "KBD conn=1 0000000000000000"]);
    cleanup(&state);
}

#[test]
fn errors_are_reported_and_cleared() {
    let state = tmp_state("err");
    let Some(mut sim) = start_sim(&state) else { return };
    sim.ok(&["pair", "1", "--passkey", "1"]);
    // the host drops the link and advertising cannot restart
    sim.send("advfail 1");
    sim.send("disconnect 1 0x13");
    let st = sim.ok(&["status"]);
    assert!(st.contains("error:   BLE"), "{st}");
    assert!(sim.lines_matching("LED").last().unwrap().ends_with("alert=24"));
    // a BLE stack reset followed by a working resync clears it again
    sim.send("advfail 0");
    sim.send("bt-reset 3");
    let st = sim.ok(&["status"]);
    assert!(!st.contains("error:"), "{st}");
    assert!(sim.lines_matching("LED").last().unwrap().ends_with("alert=0"));
    assert!(!sim.lines_matching("FLASH 24 0 0 x3").is_empty(), "red one-shot on reset");
    cleanup(&state);
}

#[test]
fn rejected_passkey_keeps_profile_empty() {
    let state = tmp_state("reject");
    let Some(sim) = start_sim(&state) else { return };
    // stdin is /dev/null: the passkey prompt reads EOF and rejects
    let out = sim.cli(&["pair", "3", "--timeout", "2"]);
    assert!(!out.status.success());
    assert!(String::from_utf8_lossy(&out.stdout).contains("Pairing rejected"));
    assert!(!sim.lines_matching("PASSKEY conn=1 accept=0").is_empty());
    let st = sim.ok(&["status"]);
    assert!(!st.contains("bonded"), "{st}");
    cleanup(&state);
}

#[test]
fn config_roundtrip_and_errors() {
    let state = tmp_state("cfg");
    let Some(sim) = start_sim(&state) else { return };
    assert!(sim.ok(&["config", "set", "name", "Desk KB"]).contains("\"Desk KB\""));
    assert!(sim.ok(&["status"]).contains("Desk KB"));
    assert!(sim.ok(&["config", "set", "pair-method", "justworks"]).contains("justworks"));
    assert!(!sim.cli(&["config", "set", "log-level", "loud"]).status.success());
    assert!(!sim.cli(&["select", "4"]).status.success());
    // Just Works pairing needs no passkey
    let out = sim.ok(&["pair", "1"]);
    assert!(out.contains("Profile 1 ready"), "{out}");
    assert!(sim.lines_matching("PASSKEY").is_empty());
    let ping = sim.ok(&["ping", "-n", "5"]);
    assert!(ping.starts_with("5 pings"), "{ping}");
    cleanup(&state);
}

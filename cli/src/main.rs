//! hidwarp: command-line tool for the HIDWarp ESP32-C6 BLE keyboard bridge.

use std::io::{BufRead, Write};
use std::thread;
use std::time::{Duration, Instant};

use anyhow::{Context, Result, bail};
use clap::{Parser, Subcommand};

use hidwarp::device::{self, Device};
use hidwarp::keys;
use hidwarp::proto::{self, Event, Link, cfg, req};

#[cfg(feature = "flash")]
mod flash;
mod live;

#[derive(Parser)]
#[command(name = "hidwarp", version, about = "Control a HIDWarp ESP32-C6 BLE keyboard bridge")]
struct Cli {
    /// Serial port (e.g. COM5, /dev/ttyACM0). Default: auto-detect the ESP32 USB Serial/JTAG.
    #[arg(short, long, global = true, env = "HIDWARP_PORT")]
    port: Option<String>,

    /// Response timeout in milliseconds.
    #[arg(long, global = true, default_value_t = 2000)]
    timeout_ms: u64,

    /// Also print device log lines while running commands.
    #[arg(short, long, global = true)]
    verbose: bool,

    #[command(subcommand)]
    cmd: Cmd,
}

#[derive(Subcommand)]
enum Cmd {
    /// List USB serial ports (* = looks like an ESP32 USB Serial/JTAG).
    Ports {
        /// Also list non-USB ports (e.g. /dev/ttyS*).
        #[arg(long)]
        all: bool,
    },
    /// Write the firmware to the board (also the first time). Keeps pairings and settings.
    #[cfg(feature = "flash")]
    Flash {
        /// Firmware file (.hex). Default: the one next to this program.
        file: Option<std::path::PathBuf>,
        /// Don't ask before writing.
        #[arg(short, long)]
        yes: bool,
        /// Check the file and find the board, but write nothing.
        #[arg(long)]
        dry_run: bool,
    },
    /// Show device info, active profile, link state and all profiles.
    Status,
    /// Stream device events and logs (Ctrl+C to stop).
    Monitor {
        /// Stop after this many seconds.
        #[arg(long)]
        duration: Option<f64>,
    },
    /// Open the pairing window for a profile and walk through pairing (passkey entry).
    Pair {
        /// Profile 1-3.
        profile: u8,
        /// Pairing window in seconds.
        #[arg(short, long, default_value_t = 60)]
        timeout: u16,
        /// Label to store for this profile (e.g. "work-laptop").
        #[arg(short, long)]
        label: Option<String>,
        /// Passkey shown by the host; asked interactively when omitted.
        #[arg(long)]
        passkey: Option<u32>,
    },
    /// Cancel an open pairing window.
    PairCancel,
    /// Forget the bonded host of a profile ("all" for every profile).
    Unpair { profile: String },
    /// Make a profile active (exclusive: the previous host is disconnected).
    Select { profile: u8 },
    /// Set a profile's label.
    Label { profile: u8, label: String },
    /// Drop the current BLE link (the bonded host will reconnect).
    Disconnect,
    /// Type text on the active host (US layout, ASCII).
    Type {
        text: String,
        /// Delay between reports in ms.
        #[arg(short, long, default_value_t = 4)]
        delay: u64,
        /// Wait up to this many seconds for the host to become READY.
        #[arg(short, long, default_value_t = 0.0)]
        wait: f64,
    },
    /// Press and release key chords, e.g. `key ctrl+alt+t enter` or `key win+r`.
    Key {
        chords: Vec<String>,
        /// Hold each chord this long (ms) before releasing.
        #[arg(long, default_value_t = 20)]
        hold: u64,
        /// Wait up to this many seconds for the host to become READY.
        #[arg(short, long, default_value_t = 0.0)]
        wait: f64,
    },
    /// Press a media/consumer key: playpause, next, prev, mute, volup, voldown, 0x00e9, ...
    Media { name: String },
    /// Send a raw 8-byte keyboard report as hex (e.g. 0200040000000000). Not released.
    Raw { hex: String },
    /// Release all keys.
    Release,
    /// Forward this terminal's keystrokes to the active host (Ctrl+] to quit).
    Live,
    /// Round-trip latency test.
    Ping {
        #[arg(short = 'n', long, default_value_t = 20)]
        count: u32,
    },
    /// Read or change device configuration.
    Config {
        #[command(subcommand)]
        action: Option<ConfigCmd>,
    },
    /// Reboot the device.
    Reboot,
}

#[derive(Subcommand)]
enum ConfigCmd {
    /// Print one setting (name, pair-method, keepalive-ms, log-level, led-level).
    Get { key: String },
    /// Change a setting, e.g. `config set name "My KB"`, `config set pair-method justworks`.
    Set { key: String, value: String },
}

fn main() {
    let cli = Cli::parse();
    if let Err(e) = run(cli) {
        eprintln!("error: {e:#}");
        std::process::exit(1);
    }
}

fn connect(cli: &Cli) -> Result<(Device, proto::Hello)> {
    let path = match &cli.port {
        Some(p) => p.clone(),
        None => device::auto_port()?,
    };
    Device::open(&path, Duration::from_millis(cli.timeout_ms))
}

fn profile_idx(p: u8) -> Result<u8> {
    if (1..=3).contains(&p) { Ok(p - 1) } else { bail!("profile must be 1, 2 or 3") }
}

fn run(cli: Cli) -> Result<()> {
    if let Cmd::Ports { all } = cli.cmd {
        let ports = device::list_ports()?;
        let shown: Vec<_> = ports.iter().filter(|p| all || p.1.starts_with("USB")).collect();
        for (name, desc, likely) in &shown {
            println!("{} {:<16} {}", if *likely { "*" } else { " " }, name, desc);
        }
        if shown.is_empty() {
            println!("no USB serial ports found{}", if all { "" } else { " (--all lists every port)" });
        }
        return Ok(());
    }
    #[cfg(feature = "flash")]
    if let Cmd::Flash { file, yes, dry_run } = cli.cmd {
        return flash::run(cli.port.as_deref(), &flash::Options { file, yes, dry_run });
    }
    let (dev, hello) = connect(&cli)?;
    let verbose = cli.verbose;
    match cli.cmd {
        Cmd::Ports { .. } => unreachable!(),
        #[cfg(feature = "flash")]
        Cmd::Flash { .. } => unreachable!(),
        Cmd::Status => print_status(&dev, &hello)?,
        Cmd::Monitor { duration } => monitor(dev, &cli.port, cli.timeout_ms, duration)?,
        Cmd::Pair { profile, timeout, label, passkey } => {
            pair(&dev, &hello, profile_idx(profile)?, timeout, label, passkey, verbose)?
        }
        Cmd::PairCancel => {
            dev.call(req::PAIR_CANCEL, &[])?;
            println!("pairing window closed");
        }
        Cmd::Unpair { profile } => {
            let idx = if profile.eq_ignore_ascii_case("all") {
                0xFF
            } else {
                profile_idx(profile.parse().context("profile must be 1-3 or 'all'")?)?
            };
            dev.call(req::UNPAIR, &[idx])?;
            println!("unpaired {}", if idx == 0xFF { "all profiles".into() } else { format!("profile {}", idx + 1) });
        }
        Cmd::Select { profile } => {
            dev.call(req::SELECT, &[profile_idx(profile)?])?;
            println!("profile {profile} active");
            print_events_for(&dev, Duration::from_millis(300), verbose);
        }
        Cmd::Label { profile, label } => {
            let idx = profile_idx(profile)?;
            set_label(&dev, idx, &label)?;
        }
        Cmd::Disconnect => {
            dev.call(req::DISCONNECT, &[])?;
            println!("disconnect requested");
        }
        Cmd::Type { text, delay, wait } => {
            wait_ready(&dev, wait)?;
            let reports = keys::text_to_reports(&text)?;
            send_reports(&dev, &reports, delay)?;
            print_events_for(&dev, Duration::ZERO, verbose);
        }
        Cmd::Key { chords, hold, wait } => {
            if chords.is_empty() {
                bail!("give at least one chord, e.g. `key enter`");
            }
            let parsed = chords.iter().map(|c| keys::parse_chord(c)).collect::<Result<Vec<_>>>()?;
            wait_ready(&dev, wait)?;
            for c in parsed {
                dev.keyboard(&c.report())?;
                thread::sleep(Duration::from_millis(hold));
                dev.keyboard(&keys::RELEASED)?;
                thread::sleep(Duration::from_millis(10));
            }
            print_events_for(&dev, Duration::ZERO, verbose);
        }
        Cmd::Media { name } => {
            let u = keys::consumer_usage(&name)?;
            dev.consumer(u)?;
            thread::sleep(Duration::from_millis(20));
            dev.consumer(0)?;
        }
        Cmd::Raw { hex } => {
            let r = parse_hex8(&hex)?;
            dev.keyboard(&r)?;
            println!("sent; keys stay down until `hidwarp release` (or the keepalive watchdog fires)");
        }
        Cmd::Release => dev.call(req::RELEASE_ALL, &[]).map(|_| ())?,
        Cmd::Live => live::run(&dev)?,
        Cmd::Ping { count } => ping(&dev, count)?,
        Cmd::Config { action } => config(&dev, action)?,
        Cmd::Reboot => {
            dev.call(req::REBOOT, &[])?;
            println!("rebooting");
        }
    }
    Ok(())
}

fn parse_hex8(s: &str) -> Result<[u8; 8]> {
    let s: String = s.chars().filter(|c| !c.is_whitespace() && *c != ':').collect();
    if s.len() != 16 {
        bail!("need exactly 8 bytes (16 hex digits)");
    }
    let mut r = [0u8; 8];
    for i in 0..8 {
        r[i] = u8::from_str_radix(&s[2 * i..2 * i + 2], 16).context("bad hex")?;
    }
    Ok(r)
}

fn send_reports(dev: &Device, reports: &[[u8; 8]], delay: u64) -> Result<()> {
    for r in reports {
        dev.keyboard(r)?;
        if delay > 0 {
            thread::sleep(Duration::from_millis(delay));
        }
    }
    Ok(())
}

fn wait_ready(dev: &Device, secs: f64) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs_f64(secs.max(0.0));
    loop {
        let st = dev.status()?;
        if st.link == Link::Ready {
            return Ok(());
        }
        if Instant::now() >= deadline {
            bail!(
                "profile {} is {} (not READY){}",
                st.active + 1,
                st.link,
                if secs == 0.0 { "; use --wait SECS to wait for the host" } else { "" }
            );
        }
        thread::sleep(Duration::from_millis(200));
    }
}

fn set_label(dev: &Device, idx: u8, label: &str) -> Result<()> {
    if label.len() > 16 {
        bail!("label is limited to 16 bytes");
    }
    let mut p = vec![idx, label.len() as u8];
    p.extend_from_slice(label.as_bytes());
    dev.call(req::SET_LABEL, &p)?;
    Ok(())
}

fn print_status(dev: &Device, hello: &proto::Hello) -> Result<()> {
    let st = dev.status()?;
    // The device repeats its active errors right after HELLO; they arrive before this reply.
    let mut errors: Vec<u8> = vec![];
    for ev in dev.drain_events() {
        if let proto::Event::Error { code, active } = ev {
            errors.retain(|&c| c != code);
            if active {
                errors.push(code);
            }
        }
    }
    println!(
        "device:  {} (firmware {}, protocol {}.{})",
        hello.name, hello.fw, hello.major, hello.minor
    );
    print!("active:  profile {}  {}", st.active + 1, st.link);
    if !st.peer.is_zero() {
        print!("  host {}", st.peer);
    }
    if st.link == Link::Pairing || st.pairing_left_s > 0 {
        print!("  (pairing window {} s left)", st.pairing_left_s);
    }
    println!();
    if matches!(st.link, Link::Secured | Link::Ready) {
        println!(
            "         {} protocol, host LEDs: {}",
            if st.proto_mode == 0 { "boot" } else { "report" },
            leds_str(st.leds)
        );
    }
    for code in &errors {
        println!("error:   {}", proto::error_name(*code));
    }
    println!();
    println!("  #  state   identity           host                         label");
    for p in &st.profiles {
        println!(
            "{} {}  {:<6}  {}  {:<27}  {}",
            if p.active { "*" } else { " " },
            p.index + 1,
            if p.bonded { "bonded" } else { "empty" },
            format!("{}", p.own).trim_end_matches(" (random)"),
            if p.bonded { p.peer.to_string() } else { "-".into() },
            p.label
        );
    }
    Ok(())
}

fn leds_str(l: u8) -> String {
    let mut v = vec![];
    if l & 1 != 0 {
        v.push("NUM");
    }
    if l & 2 != 0 {
        v.push("CAPS");
    }
    if l & 4 != 0 {
        v.push("SCROLL");
    }
    if v.is_empty() { "none".into() } else { v.join(" ") }
}

fn print_events_for(dev: &Device, d: Duration, verbose: bool) {
    let end = Instant::now() + d;
    loop {
        let left = end.saturating_duration_since(Instant::now());
        match dev.next_event(left) {
            Ok(Some(e)) => {
                if verbose || !matches!(e, Event::Log { .. }) {
                    println!("  {e}");
                }
            }
            _ => break,
        }
    }
}

/// Streams events; survives device resets / re-plugs by reopening the port.
fn monitor(dev: Device, port: &Option<String>, timeout_ms: u64, duration: Option<f64>) -> Result<()> {
    let start = Instant::now();
    let end = duration.map(|d| start + Duration::from_secs_f64(d));
    let expired = || end.is_some_and(|end| Instant::now() >= end);
    let stamp = || start.elapsed().as_secs_f64();
    eprintln!("monitoring (Ctrl+C to stop)");
    let mut dev = Some(dev);
    loop {
        if expired() {
            return Ok(());
        }
        let Some(d) = &dev else {
            // reconnecting: the port disappears briefly while the chip resets
            thread::sleep(Duration::from_millis(300));
            let path = match port {
                Some(p) => Ok(p.clone()),
                None => device::auto_port(),
            };
            if let Ok((d, h)) = path.and_then(|p| Device::open(&p, Duration::from_millis(timeout_ms))) {
                println!("{:>9.3}  -- reconnected ({} firmware {})", stamp(), h.name, h.fw);
                dev = Some(d);
            }
            continue;
        };
        match d.next_event(Duration::from_millis(200)) {
            Ok(Some(e)) => {
                println!("{:>9.3}  {}", stamp(), e);
                std::io::stdout().flush().ok();
            }
            Ok(None) => {}
            Err(_) => {
                println!("{:>9.3}  -- device disconnected, waiting for it to come back", stamp());
                dev = None;
            }
        }
    }
}

fn pair(
    dev: &Device,
    hello: &proto::Hello,
    idx: u8,
    timeout: u16,
    label: Option<String>,
    passkey: Option<u32>,
    verbose: bool,
) -> Result<()> {
    dev.drain_events();
    if let Some(l) = &label {
        set_label(dev, idx, l)?;
    }
    let mut pl = vec![idx];
    pl.extend_from_slice(&timeout.to_le_bytes());
    dev.call(req::PAIR_START, &pl)?;
    println!(
        "Pairing window open on profile {} for {timeout} s.\n\
         On the host, open Bluetooth settings and add the device \"{}\".",
        idx + 1,
        hello.name
    );
    let mut paired = false;
    let mut ready_deadline = None;
    let window_end = Instant::now() + Duration::from_secs(timeout as u64 + 5);
    loop {
        if let Some(d) = ready_deadline {
            if Instant::now() > d {
                println!("Paired. The host has not enabled key reports yet; it may finish setup shortly.");
                return Ok(());
            }
        } else if Instant::now() > window_end {
            bail!("no pairing result received");
        }
        let Some(ev) = dev.next_event(Duration::from_millis(250))? else { continue };
        match &ev {
            Event::PasskeyRequest { .. } => {
                let pk = match passkey {
                    Some(p) => {
                        println!("Host requests passkey; sending {p:06}");
                        Some(p)
                    }
                    None => prompt_passkey()?,
                };
                match pk {
                    Some(p) => {
                        let mut b = vec![1u8];
                        b.extend_from_slice(&p.to_le_bytes());
                        dev.call(req::PASSKEY, &b)?;
                    }
                    None => {
                        dev.call(req::PASSKEY, &[0, 0, 0, 0, 0])?;
                        println!("Pairing rejected.");
                    }
                }
            }
            Event::Pairing { result, reason, .. } => match *result {
                proto::PAIR_OPENED => {}
                proto::PAIR_SUCCESS => {
                    paired = true;
                    println!("Bonded.");
                    ready_deadline = Some(Instant::now() + Duration::from_secs(15));
                }
                proto::PAIR_FAILED => {
                    println!(
                        "Pairing attempt failed (reason 0x{reason:02x}); the window stays open, retry from the host."
                    );
                }
                proto::PAIR_TIMEOUT => bail!("pairing window timed out"),
                proto::PAIR_CANCELLED if !paired => bail!("pairing cancelled"),
                _ => {}
            },
            Event::Link { link: Link::Ready, peer, .. } if paired => {
                println!("Profile {} ready: host {peer}.", idx + 1);
                return Ok(());
            }
            Event::Link { .. } => println!("  {ev}"),
            Event::Log { .. } | Event::Profile(_) if !verbose => {}
            _ => println!("  {ev}"),
        }
    }
}

fn prompt_passkey() -> Result<Option<u32>> {
    let stdin = std::io::stdin();
    loop {
        print!("Enter the 6-digit passkey shown on the host (empty = reject): ");
        std::io::stdout().flush().ok();
        let mut line = String::new();
        if stdin.lock().read_line(&mut line)? == 0 {
            return Ok(None);
        }
        let t: String = line.chars().filter(|c| !c.is_whitespace()).collect();
        if t.is_empty() {
            return Ok(None);
        }
        match t.parse::<u32>() {
            Ok(v) if v <= 999_999 => return Ok(Some(v)),
            _ => println!("  not a 6-digit number"),
        }
    }
}

fn ping(dev: &Device, count: u32) -> Result<()> {
    let mut times = Vec::with_capacity(count as usize);
    for i in 0..count {
        let payload: Vec<u8> = (0..16).map(|j| (i as u8).wrapping_add(j)).collect();
        let t = Instant::now();
        let d = dev.call(req::PING, &payload)?;
        times.push(t.elapsed());
        if d != payload {
            bail!("ping payload mismatch");
        }
    }
    times.sort();
    let avg = times.iter().sum::<Duration>() / count.max(1);
    println!(
        "{count} pings: min {:.2} ms, avg {:.2} ms, max {:.2} ms",
        times[0].as_secs_f64() * 1e3,
        avg.as_secs_f64() * 1e3,
        times[times.len() - 1].as_secs_f64() * 1e3
    );
    Ok(())
}

fn config_key(name: &str) -> Result<u8> {
    Ok(match name {
        "name" => cfg::NAME,
        "pair-method" | "pair_method" => cfg::PAIR_METHOD,
        "keepalive-ms" | "keepalive" => cfg::KEEPALIVE_MS,
        "log-level" | "log_level" => cfg::LOG_LEVEL,
        "led-level" | "led" => cfg::LED_LEVEL,
        _ => bail!("unknown setting '{name}' (name, pair-method, keepalive-ms, log-level, led-level)"),
    })
}

fn config_show(key: u8, v: &[u8]) -> String {
    let mut r = proto::Rd::new(v);
    let s = match key {
        cfg::NAME => r.str8().map(|s| format!("\"{s}\"")),
        cfg::PAIR_METHOD => r.u8().map(|m| if m == 0 { "passkey".into() } else { "justworks".into() }),
        cfg::KEEPALIVE_MS => r.u16().map(|v| v.to_string()),
        cfg::LOG_LEVEL => r.u8().map(|l| proto::log_level_name(l).to_ascii_lowercase()),
        cfg::LED_LEVEL => r.u8().map(|v| v.to_string()),
        _ => None,
    };
    s.unwrap_or_else(|| format!("{v:02x?}"))
}

fn config(dev: &Device, action: Option<ConfigCmd>) -> Result<()> {
    const NAMES: [(&str, u8); 5] = [
        ("name", cfg::NAME),
        ("pair-method", cfg::PAIR_METHOD),
        ("keepalive-ms", cfg::KEEPALIVE_MS),
        ("log-level", cfg::LOG_LEVEL),
        ("led-level", cfg::LED_LEVEL),
    ];
    let get = |k: u8| -> Result<String> {
        let d = dev.call(req::CONFIG_GET, &[k])?;
        Ok(config_show(k, d.get(1..).unwrap_or_default()))
    };
    match action {
        None => {
            for (n, k) in NAMES {
                println!("{n:<13} {}", get(k)?);
            }
        }
        Some(ConfigCmd::Get { key }) => println!("{}", get(config_key(&key)?)?),
        Some(ConfigCmd::Set { key, value }) => {
            let k = config_key(&key)?;
            let mut p = vec![k];
            match k {
                cfg::NAME => {
                    if value.is_empty() || value.len() > 24 {
                        bail!("name must be 1-24 bytes");
                    }
                    p.push(value.len() as u8);
                    p.extend_from_slice(value.as_bytes());
                }
                cfg::PAIR_METHOD => p.push(match value.to_ascii_lowercase().as_str() {
                    "passkey" | "0" => 0,
                    "justworks" | "just-works" | "1" => 1,
                    _ => bail!("pair-method is 'passkey' or 'justworks'"),
                }),
                cfg::KEEPALIVE_MS => {
                    let v: u16 = value.parse().context("keepalive-ms is 0-65535")?;
                    p.extend_from_slice(&v.to_le_bytes());
                }
                cfg::LOG_LEVEL => p.push(match value.to_ascii_lowercase().as_str() {
                    "none" | "0" => 0,
                    "error" | "1" => 1,
                    "warn" | "2" => 2,
                    "info" | "3" => 3,
                    "debug" | "4" => 4,
                    _ => bail!("log-level is none, error, warn, info or debug"),
                }),
                cfg::LED_LEVEL => p.push(value.parse().context("led-level is 0-255")?),
                _ => unreachable!(),
            }
            dev.call(req::CONFIG_SET, &p)?;
            println!("{key} = {}", get(k)?);
        }
    }
    Ok(())
}

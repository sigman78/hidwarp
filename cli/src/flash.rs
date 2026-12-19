//! `hidwarp flash`: writes a release's firmware file to the board, without ESP-IDF or Python.
//!
//! The file is Intel HEX. It has a gap where the NVS partition is, so pairings and settings
//! survive an update.

use std::io::{IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::thread::sleep;
use std::time::{Duration, Instant};

use anyhow::{Context, Result, anyhow, bail, ensure};
use espflash::connection::{Connection, ResetAfterOperation, ResetBeforeOperation};
use espflash::flasher::Flasher;
use espflash::image_format::Segment;
use espflash::target::{Chip, ProgressCallbacks};
use serialport::{FlowControl, SerialPortType, UsbPortInfo};

use hidwarp::device::{Device, USJ_PID, USJ_VID};

/// How long to wait for a board to be plugged in, and for the port to become free.
const PLUG_IN: Duration = Duration::from_secs(60);
const PORT_FREE: Duration = Duration::from_secs(8);
const RESTART: Duration = Duration::from_secs(15);

pub struct Options {
    pub file: Option<PathBuf>,
    pub yes: bool,
    pub dry_run: bool,
}

pub fn run(port: Option<&str>, o: &Options) -> Result<()> {
    let file = match &o.file {
        Some(f) => f.clone(),
        None => bundled_file()?,
    };
    let text = std::fs::read_to_string(&file).with_context(|| format!("reading {}", file.display()))?;
    let parts = parse_hex(&text).with_context(|| format!("{} is not a firmware file", file.display()))?;
    println!("Firmware: {}", file.display());

    let (name, info) = choose_port(port)?;
    println!("Board:    {name}");
    if o.dry_run {
        for (addr, data) in &parts {
            println!("  would write {} bytes at 0x{addr:x}", data.len());
        }
        return Ok(());
    }
    if !o.yes && !confirm("This replaces the program on the board. Pairings are kept. Continue?")? {
        bail!("cancelled");
    }

    let serial = open_port(&name)?;
    let conn =
        Connection::new(serial, info, ResetAfterOperation::HardReset, ResetBeforeOperation::DefaultReset, 115_200);
    let mut flasher = Flasher::connect(conn, true, true, false, Some(Chip::Esp32c6), None).map_err(|e| {
        anyhow!(
            "{e}\nIf the board is an ESP32-C6: hold BOOT, press and release RESET, release BOOT, then try again"
        )
    })?;
    let segments: Vec<Segment> = parts.iter().map(|(a, d)| Segment::new(*a, d)).collect();
    flasher.write_bins_to_flash(&segments, &mut Progress::default()).context(
        "writing failed; the board may not start until it is flashed again, which is safe to do",
    )?;
    drop(flasher); // frees the port

    print!("Restarting the board... ");
    std::io::stdout().flush().ok();
    let end = Instant::now() + RESTART;
    loop {
        match Device::open(&name, Duration::from_millis(700)) {
            Ok((_, h)) => {
                println!("done: {} firmware {} is running.", h.name, h.fw);
                return Ok(());
            }
            Err(_) if Instant::now() < end => sleep(Duration::from_millis(300)),
            Err(e) => {
                println!();
                return Err(e.context("the firmware was written, but the board did not answer; press RESET or replug it"));
            }
        }
    }
}

/// The firmware file that a release puts next to the program.
fn bundled_file() -> Result<PathBuf> {
    let exe = std::env::current_exe()?;
    let dir = exe.parent().unwrap_or(Path::new("."));
    let mut found: Vec<PathBuf> = std::fs::read_dir(dir)?
        .filter_map(|e| Some(e.ok()?.path()))
        .filter(|p| p.extension().is_some_and(|x| x.eq_ignore_ascii_case("hex")))
        .collect();
    match found.len() {
        1 => Ok(found.remove(0)),
        0 => bail!("no firmware file (.hex) in {}; name one: hidwarp flash FILE", dir.display()),
        _ => bail!("several firmware files in {}; name one: hidwarp flash FILE", dir.display()),
    }
}

/// The port to flash. Never opens a port to find out what it is: another board must not be reset.
fn choose_port(wanted: Option<&str>) -> Result<(String, UsbPortInfo)> {
    let usb_ports = || -> Result<Vec<(String, UsbPortInfo)>> {
        Ok(serialport::available_ports()?
            .into_iter()
            .filter_map(|p| match p.port_type {
                SerialPortType::UsbPort(u) => Some((p.port_name, u)),
                _ => None,
            })
            .collect())
    };
    if let Some(w) = wanted {
        return usb_ports()?
            .into_iter()
            .find(|p| p.0.eq_ignore_ascii_case(w))
            .ok_or_else(|| anyhow!("no USB serial port {w}"));
    }
    let end = Instant::now() + PLUG_IN;
    let mut told = false;
    loop {
        let mut c: Vec<_> =
            usb_ports()?.into_iter().filter(|p| p.1.vid == USJ_VID && p.1.pid == USJ_PID).collect();
        match c.len() {
            1 => return Ok(c.remove(0)),
            0 if Instant::now() >= end => {
                bail!("no board found. Use a USB cable that carries data, not a charge-only one")
            }
            0 => {
                if !told {
                    println!("Plug in the board (ESP32-C6, USB-C)...");
                    told = true;
                }
                sleep(Duration::from_millis(500));
            }
            _ => return pick(c),
        }
    }
}

/// Several boards look alike over USB, so the person has to say which one to overwrite.
fn pick(mut ports: Vec<(String, UsbPortInfo)>) -> Result<(String, UsbPortInfo)> {
    let names = ports.iter().map(|p| p.0.as_str()).collect::<Vec<_>>().join(", ");
    println!("Several boards are connected: {names}");
    ensure!(std::io::stdin().is_terminal(), "name the board's port with --port, or unplug the others");
    print!("Port of the board to write to (or unplug the others and try again): ");
    std::io::stdout().flush()?;
    let mut s = String::new();
    std::io::stdin().read_line(&mut s)?;
    let i = ports
        .iter()
        .position(|p| p.0.eq_ignore_ascii_case(s.trim()))
        .ok_or_else(|| anyhow!("no such port; nothing was written"))?;
    Ok(ports.swap_remove(i))
}

fn confirm(question: &str) -> Result<bool> {
    ensure!(std::io::stdin().is_terminal(), "add --yes to flash without a question");
    print!("{question} [Y/n] ");
    std::io::stdout().flush()?;
    let mut s = String::new();
    ensure!(std::io::stdin().read_line(&mut s)? > 0, "cancelled");
    Ok(matches!(s.trim().to_ascii_lowercase().as_str(), "" | "y" | "yes"))
}

/// Opens the port, waiting a little for a program that is just closing (the tray app).
fn open_port(name: &str) -> Result<espflash::connection::Port> {
    let end = Instant::now() + PORT_FREE;
    loop {
        match serialport::new(name, 115_200).flow_control(FlowControl::None).open_native() {
            Ok(p) => return Ok(p),
            Err(_) if Instant::now() < end => sleep(Duration::from_millis(250)),
            Err(e) => bail!("cannot open {name}: {e}. Close the HIDWarp tray app and other programs that use it"),
        }
    }
}

#[derive(Default)]
struct Progress {
    addr: u32,
    total: usize,
    shown: usize,
}

impl Progress {
    fn show(&self, what: &str) {
        print!("\r  0x{:05x}  {what:<12}", self.addr);
        std::io::stdout().flush().ok();
    }
}

impl ProgressCallbacks for Progress {
    fn init(&mut self, addr: u32, total: usize) {
        *self = Progress { addr, total, shown: 0 };
        self.show("writing 0%");
    }
    fn update(&mut self, current: usize) {
        let pct = current * 100 / self.total.max(1);
        if pct != self.shown {
            self.shown = pct;
            self.show(&format!("writing {pct}%"));
        }
    }
    fn verifying(&mut self) {
        self.show("verifying");
    }
    fn finish(&mut self, _skipped: bool) {
        self.show("ok");
        println!();
    }
}

/// Parses Intel HEX into contiguous pieces `(address, data)`, padded with FF to 4 bytes.
fn parse_hex(text: &str) -> Result<Vec<(u32, Vec<u8>)>> {
    let mut parts: Vec<(u32, Vec<u8>)> = Vec::new();
    let mut base = 0u32;
    let mut ended = false;
    for (i, line) in text.lines().map(str::trim).enumerate().filter(|(_, l)| !l.is_empty()) {
        let n = i + 1;
        ensure!(!ended, "line {n}: data after the end record");
        let hex = line.strip_prefix(':').with_context(|| format!("line {n}: no ':'"))?;
        ensure!(hex.is_ascii() && hex.len() % 2 == 0, "line {n}: malformed");
        let b = (0..hex.len())
            .step_by(2)
            .map(|k| u8::from_str_radix(&hex[k..k + 2], 16))
            .collect::<Result<Vec<u8>, _>>()
            .with_context(|| format!("line {n}: malformed"))?;
        ensure!(b.len() >= 5 && b.len() == b[0] as usize + 5, "line {n}: wrong length");
        ensure!(b.iter().fold(0u8, |s, x| s.wrapping_add(*x)) == 0, "line {n}: wrong checksum");
        let (offset, data) = (u16::from_be_bytes([b[1], b[2]]) as u32, &b[4..b.len() - 1]);
        match (b[3], data) {
            (0, _) => {
                let addr = base.checked_add(offset).with_context(|| format!("line {n}: address"))?;
                match parts.last_mut() {
                    Some((a, d)) if *a as usize + d.len() == addr as usize => d.extend_from_slice(data),
                    _ => parts.push((addr, data.to_vec())),
                }
            }
            (1, _) => ended = true,
            (2, [h, l]) => base = (u16::from_be_bytes([*h, *l]) as u32) << 4,
            (4, [h, l]) => base = (u16::from_be_bytes([*h, *l]) as u32) << 16,
            (3 | 5, _) => {} // start address: not used
            (t, _) => bail!("line {n}: record type {t}"),
        }
    }
    ensure!(ended, "the file is cut short");
    ensure!(!parts.is_empty(), "the file is empty");
    for (_, d) in &mut parts {
        d.resize(d.len().next_multiple_of(4), 0xFF);
    }
    Ok(parts)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rec(ty: u8, addr: u16, data: &[u8]) -> String {
        let mut b = vec![data.len() as u8, (addr >> 8) as u8, addr as u8, ty];
        b.extend_from_slice(data);
        b.push(b.iter().fold(0u8, |s, x| s.wrapping_add(*x)).wrapping_neg());
        format!(":{}\n", b.iter().map(|x| format!("{x:02X}")).collect::<String>())
    }

    #[test]
    fn joins_records_and_keeps_gaps() {
        let t = rec(4, 0, &[0, 0])
            + &rec(0, 0, &[1, 2, 3, 4])
            + &rec(0, 4, &[5, 6])
            + &rec(0, 0x8000, &[7; 4])
            + &rec(4, 0, &[0, 1])
            + &rec(0, 0, &[8; 4])
            + &rec(1, 0, &[]);
        let p = parse_hex(&t).unwrap();
        assert_eq!(p, [(0, vec![1, 2, 3, 4, 5, 6, 0xFF, 0xFF]), (0x8000, vec![7; 4]), (0x10000, vec![8; 4])]);
    }

    #[test]
    fn joins_across_a_64k_boundary() {
        let t = rec(0, 0xFFFC, &[1; 4]) + &rec(4, 0, &[0, 1]) + &rec(0, 0, &[2; 4]) + &rec(1, 0, &[]);
        assert_eq!(parse_hex(&t).unwrap(), [(0xFFFC, vec![1, 1, 1, 1, 2, 2, 2, 2])]);
    }

    #[test]
    fn rejects_damaged_files() {
        let good = rec(0, 0, &[1, 2, 3, 4]);
        assert!(parse_hex(&good).is_err(), "no end record");
        assert!(parse_hex(&(good.replace("01020304", "01020305") + &rec(1, 0, &[]))).is_err(), "checksum");
        assert!(parse_hex(&rec(1, 0, &[])).is_err(), "no data");
        assert!(parse_hex("\u{e9}binary").is_err());
        assert!(parse_hex(":00é").is_err());
    }
}

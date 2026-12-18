//! Minimal logger: a file (and stderr when a console is attached). The tray app has no
//! console, so the log file is the place to look when something goes wrong.

use std::fs::{File, OpenOptions};
use std::io::Write;
use std::path::Path;
use std::sync::Mutex;
use std::time::{SystemTime, UNIX_EPOCH};

static SINK: Mutex<Option<File>> = Mutex::new(None);
static STDERR: Mutex<bool> = Mutex::new(false);

/// Starts logging to `path`. A log over 1 MB is rotated to `<path>.old` first.
pub fn init(path: &Path, echo_stderr: bool) {
    if let Ok(m) = std::fs::metadata(path)
        && m.len() > 1_000_000
    {
        let _ = std::fs::rename(path, path.with_extension("log.old"));
    }
    if let Some(dir) = path.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    *SINK.lock().unwrap() = OpenOptions::new().create(true).append(true).open(path).ok();
    *STDERR.lock().unwrap() = echo_stderr;
}

pub fn line(msg: std::fmt::Arguments) {
    let t = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
    let secs = t.as_secs() % 86_400;
    let text = format!(
        "{:02}:{:02}:{:02}.{:03} {}\n",
        secs / 3600,
        secs / 60 % 60,
        secs % 60,
        t.subsec_millis(),
        msg
    );
    if let Some(f) = SINK.lock().unwrap().as_mut() {
        let _ = f.write_all(text.as_bytes());
    }
    if *STDERR.lock().unwrap() || cfg!(test) {
        eprint!("{text}");
    }
}

/// `logln!("fmt", args…)`: one timestamped (UTC) line.
#[macro_export]
macro_rules! logln {
    ($($a:tt)*) => { $crate::log::line(format_args!($($a)*)) };
}

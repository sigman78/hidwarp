//! Windows app: tray icon and menu, notifications, safety checks, thread wiring.
//!
//! Threads:
//! * **UI** (this one): tray icon, menu, overlay, pairing dialog, session/desktop checks.
//! * **hook**: the `WH_KEYBOARD_LL` hook and the routing engine (see `hook.rs`).
//! * **worker**: the device connection (see `worker.rs`).

mod hook;
mod overlay;
mod pair;
mod sys;

use std::cell::RefCell;
use std::collections::HashMap;
use std::ptr::null_mut;
use std::sync::mpsc::{self, Receiver, Sender};
use std::time::{Duration, Instant};

use anyhow::{Result, bail};
use hidwarp::proto::{Link, Status};
use windows_sys::Win32::Foundation::{
    ERROR_ALREADY_EXISTS, GetLastError, HWND, LPARAM, LRESULT, POINT, WPARAM,
};
use windows_sys::Win32::System::Console::{ATTACH_PARENT_PROCESS, AttachConsole};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::RemoteDesktop::{NOTIFY_FOR_THIS_SESSION, WTSRegisterSessionNotification};
use windows_sys::Win32::System::Threading::CreateMutexW;
use windows_sys::Win32::UI::HiDpi::{DPI_AWARENESS_CONTEXT_SYSTEM_AWARE, SetProcessDpiAwarenessContext};
use windows_sys::Win32::UI::Shell::{
    NIF_ICON, NIF_INFO, NIF_MESSAGE, NIF_SHOWTIP, NIF_TIP, NIIF_INFO, NIIF_NOSOUND, NIIF_WARNING, NIM_ADD,
    NIM_DELETE, NIM_MODIFY, NIM_SETVERSION, NIN_SELECT, NOTIFYICON_VERSION_4, NOTIFYICONDATAW,
    Shell_NotifyIconW, ShellExecuteW,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    AppendMenuW, CreatePopupMenu, CreateWindowExW, DefWindowProcW, DestroyIcon, DestroyMenu, DestroyWindow,
    DispatchMessageW, FindWindowW, GetCursorPos, GetMessageW, GetSystemMetrics, HICON, HMENU, IDYES,
    IsDialogMessageW, KillTimer, MB_ICONERROR, MB_ICONWARNING, MB_OK, MB_YESNO, MF_CHECKED, MF_GRAYED,
    MF_POPUP, MF_SEPARATOR, MF_STRING, MSG, MessageBoxW, PostMessageW, PostQuitMessage, RegisterClassExW,
    RegisterWindowMessageW, SM_CXSMICON, SW_SHOWNORMAL, SetForegroundWindow, SetTimer, TPM_BOTTOMALIGN,
    TPM_RETURNCMD, TPM_RIGHTBUTTON, TrackPopupMenuEx, TranslateMessage, WM_APP, WM_CLOSE, WM_CONTEXTMENU,
    WM_DESTROY, WM_ENDSESSION, WM_NULL, WM_POWERBROADCAST, WM_QUERYENDSESSION, WM_TIMER,
    WM_WTSSESSION_CHANGE, WNDCLASSEXW,
};

use crate::engine::Mode;
use crate::icon::{self, Look};
use crate::logln;
use crate::worker::{self, Conn, Host, Msg, Snapshot, UiEvent, Worker};
use hook::HookRef;
use sys::{copy_wide, wide};

const WM_TRAY: u32 = WM_APP + 10;
const WM_UI: u32 = WM_APP + 11;
const TIMER_POLL: usize = 1;
const TIMER_FLASH: usize = 2;

const CMD_LOCAL: usize = 100;
const CMD_FORWARD: usize = 101; // +profile
const CMD_PAIR: usize = 110; // +profile
const CMD_UNPAIR: usize = 120; // +profile
const CMD_PAUSE: usize = 130;
const CMD_AUTOSTART: usize = 131;
const CMD_LOG: usize = 132;
const CMD_KEEP_BANNER: usize = 133;
const CMD_EXIT: usize = 199;

const PBT_APMSUSPEND: usize = 4;
const NIN_KEYSELECT_: u32 = NIN_SELECT | 1; // NINF_KEY | NIN_SELECT
const WTS_CONSOLE_DISCONNECT: usize = 2;
const WTS_REMOTE_DISCONNECT: usize = 4;
const WTS_SESSION_LOCK: usize = 7;

struct Args {
    port: Option<String>,
    no_block: bool,
    dump: bool,
    accept_injected: bool,
    exit: bool,
}

fn parse_args() -> Result<Args> {
    let mut a = Args { port: None, no_block: false, dump: false, accept_injected: false, exit: false };
    let mut it = std::env::args().skip(1);
    while let Some(s) = it.next() {
        match s.as_str() {
            "--port" | "-p" => {
                // remembered for later starts (e.g. "Start with Windows"); "auto" forgets it
                let v = it.next().unwrap_or_default();
                if v.eq_ignore_ascii_case("auto") {
                    sys::set_setting_string("Port", "");
                } else {
                    sys::set_setting_string("Port", &v);
                    a.port = Some(v);
                }
            }
            "--no-block" => a.no_block = true,
            "--dump" => {
                a.dump = true;
                a.no_block = true;
            }
            // test aid (undocumented): synthetic keys drive the engine like real ones
            "--accept-injected" => a.accept_injected = true,
            "--exit" => a.exit = true,
            "-h" | "--help" => bail!(
                "hidwarp-tray [--port COMx|auto] [--no-block] [--dump] [--exit]\n\n\
                 --port COMx   use this port and remember it; \"auto\" forgets it and probes\n\
                 \x20             every ESP32 USB Serial/JTAG port (also: HIDWARP_PORT)\n\
                 --no-block    never swallow keys: they reach Windows and the host (testing)\n\
                 --dump        log every key event with its mapping (implies --no-block)\n\
                 --exit        close the running instance"
            ),
            other => bail!("unknown argument {other:?} (try --help)"),
        }
    }
    if a.port.is_none() {
        a.port = std::env::var("HIDWARP_PORT").ok().filter(|s| !s.is_empty());
    }
    if a.port.is_none() {
        a.port = sys::setting_string("Port");
    }
    Ok(a)
}

fn message_box(text: &str, flags: u32) -> i32 {
    let (t, c) = (wide(text), wide("HIDWarp"));
    unsafe { MessageBoxW(null_mut(), t.as_ptr(), c.as_ptr(), flags) }
}

pub fn main() {
    if let Err(e) = run() {
        logln!("fatal: {e:#}");
        message_box(&format!("{e:#}"), MB_OK | MB_ICONERROR);
    }
}

// ------------------------------------------------------------------ worker host

/// The worker's view of the platform.
struct WinHost {
    hook: HookRef,
    ui_tx: Sender<UiEvent>,
    hwnd: usize,
}

impl Host for WinHost {
    fn force_mode(&self, m: Mode) {
        self.hook.set_mode(m);
    }
    fn ui(&self, ev: UiEvent) {
        let _ = self.ui_tx.send(ev);
        unsafe { PostMessageW(self.hwnd as HWND, WM_UI, 0, 0) };
    }
    fn caps_lock(&self) -> bool {
        sys::caps_lock()
    }
    fn set_caps_lock(&self, on: bool) {
        logln!("caps lock -> {on}");
        sys::set_caps_lock(on);
    }
}

// ------------------------------------------------------------------ app state

struct App {
    hwnd: HWND,
    overlay: HWND,
    hook: HookRef,
    tx: Sender<Msg>,
    ui_rx: Receiver<UiEvent>,
    snap: Option<Snapshot>,
    icons: HashMap<Look, HICON>,
    icon_size: usize,
    look: Option<Look>,
    tip: String,
    taskbar_created: u32,
    self_elevated: bool,
    /// Last safety-check results (to act on transitions only).
    secure: bool,
    elevated_fg: bool,
    shown_mode: Mode,
    flash_until: Option<Instant>,
    /// Setting: while forwarding, show the banner all the time instead of the pill.
    keep_banner: bool,
    no_block: bool,
}

thread_local! {
    static APP: RefCell<Option<App>> = const { RefCell::new(None) };
}

/// Runs `f` on the app state unless it is already borrowed (re-entrant window message).
fn with_app<R>(f: impl FnOnce(&mut App) -> R) -> Option<R> {
    APP.with(|a| {
        let mut a = a.try_borrow_mut().ok()?;
        a.as_mut().map(f)
    })
}

fn run() -> Result<()> {
    let args = parse_args();
    if args.as_ref().is_err() || args.as_ref().is_ok_and(|a| a.dump) {
        unsafe { AttachConsole(ATTACH_PARENT_PROCESS) };
    }
    let args = match args {
        Ok(a) => a,
        Err(e) => {
            eprintln!("{e}");
            message_box(&format!("{e}"), MB_OK);
            return Ok(());
        }
    };
    if args.exit {
        let class = wide("hidwarpTray");
        unsafe {
            let w = FindWindowW(class.as_ptr(), std::ptr::null());
            if !w.is_null() {
                PostMessageW(w, WM_CLOSE, 0, 0);
            }
        }
        return Ok(());
    }
    crate::log::init(&sys::log_path(), args.dump);
    logln!("---- hidwarp-tray {} starting (no_block={})", env!("CARGO_PKG_VERSION"), args.no_block);

    unsafe {
        let name = wide("Local\\hidwarp-tray-single-instance");
        CreateMutexW(std::ptr::null(), 0, name.as_ptr());
        if GetLastError() == ERROR_ALREADY_EXISTS {
            bail!("hidwarp-tray is already running (see the tray).");
        }
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    }

    let hwnd = create_main_window()?;
    let overlay = overlay::create();

    let (tx, rx) = mpsc::channel::<Msg>();
    let (ui_tx, ui_rx) = mpsc::channel::<UiEvent>();
    let last = sys::setting_u32("LastProfile").unwrap_or(0).min(2) as u8;
    let (hook, hook_join) = hook::spawn(
        tx.clone(),
        last,
        hook::Options { no_block: args.no_block, dump: args.dump, accept_injected: args.accept_injected },
    )?;
    let host = WinHost { hook, ui_tx, hwnd: hwnd as usize };
    let worker = Worker::new(host, rx, worker::serial_opener(args.port.clone()));
    let worker_join =
        std::thread::Builder::new().name("hidwarp-worker".into()).spawn(move || worker.run())?;

    let icon_size = unsafe { GetSystemMetrics(SM_CXSMICON) }.max(16) as usize;
    let app = App {
        hwnd,
        overlay,
        hook,
        tx,
        ui_rx,
        snap: None,
        icons: HashMap::new(),
        icon_size,
        look: None,
        tip: String::new(),
        taskbar_created: unsafe { RegisterWindowMessageW(wide("TaskbarCreated").as_ptr()) },
        self_elevated: sys::self_elevated(),
        secure: false,
        elevated_fg: false,
        shown_mode: Mode::Local,
        flash_until: None,
        keep_banner: sys::setting_u32("KeepBanner").unwrap_or(0) != 0,
        no_block: args.no_block,
    };
    APP.with(|a| *a.borrow_mut() = Some(app));
    with_app(|a| {
        a.add_tray_icon();
        a.refresh();
    });
    unsafe {
        WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION);
        SetTimer(hwnd, TIMER_POLL, 200, None);
    }
    if args.no_block {
        with_app(|a| {
            a.balloon("HIDWarp: test mode", "Keys are never blocked: they reach Windows and the host.", false)
        });
    }

    // message loop
    let mut msg = MSG::default();
    while unsafe { GetMessageW(&mut msg, null_mut(), 0, 0) } > 0 {
        if let Some(d) = pair::hwnd()
            && unsafe { IsDialogMessageW(d, &msg) } != 0
        {
            continue;
        }
        unsafe {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    // shutdown: the hook goes local and tells the worker to quit; the worker releases keys
    // on the device and restores Caps Lock
    let _ = hook_join.join();
    let _ = worker_join.join();
    logln!("exit");
    Ok(())
}

fn create_main_window() -> Result<HWND> {
    let class = wide("hidwarpTray");
    unsafe {
        let hinst = GetModuleHandleW(null_mut());
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            lpfnWndProc: Some(main_proc),
            hInstance: hinst,
            lpszClassName: class.as_ptr(),
            ..Default::default()
        };
        RegisterClassExW(&wc);
        // a hidden top-level window (not message-only: it must get TaskbarCreated)
        let hwnd = CreateWindowExW(
            0,
            class.as_ptr(),
            class.as_ptr(),
            0,
            0,
            0,
            0,
            0,
            null_mut(),
            null_mut(),
            hinst,
            null_mut(),
        );
        if hwnd.is_null() {
            bail!("CreateWindowEx failed: {}", std::io::Error::last_os_error());
        }
        Ok(hwnd)
    }
}

/// Begins an orderly exit (menu, logoff).
fn shutdown(hwnd: HWND) {
    let hook = with_app(|a| {
        a.remove_tray_icon();
        overlay::hide(a.overlay);
        a.hook
    });
    if let Some(h) = hook {
        h.exit();
    }
    unsafe {
        KillTimer(hwnd, TIMER_POLL);
        DestroyWindow(hwnd);
    }
}

// ------------------------------------------------------------------ helpers on App

fn profile_text(st: &Status, p: usize) -> String {
    match st.profiles.get(p) {
        Some(pr) if pr.bonded && !pr.label.is_empty() => pr.label.clone(),
        Some(pr) if pr.bonded => format!("host {}", pr.peer.to_string().split(' ').next().unwrap_or("")),
        _ => "not paired".into(),
    }
}

fn link_text(l: Link) -> &'static str {
    match l {
        Link::Idle => "idle",
        Link::Advertising => "waiting for host",
        Link::Pairing => "pairing",
        Link::Connected => "connecting",
        Link::Secured => "securing",
        Link::Ready => "connected",
        Link::Switching => "switching",
        Link::Unknown(_) => "?",
    }
}

impl App {
    fn nid(&self) -> NOTIFYICONDATAW {
        NOTIFYICONDATAW {
            cbSize: std::mem::size_of::<NOTIFYICONDATAW>() as u32,
            hWnd: self.hwnd,
            uID: 1,
            ..Default::default()
        }
    }

    fn icon(&mut self, look: Look) -> HICON {
        let size = self.icon_size;
        *self.icons.entry(look).or_insert_with(|| sys::make_icon(&icon::render(look, size)))
    }

    fn add_tray_icon(&mut self) {
        let look = self.look.unwrap_or(Look::Offline);
        let mut nid = self.nid();
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        nid.uCallbackMessage = WM_TRAY;
        nid.hIcon = self.icon(look);
        copy_wide(&mut nid.szTip, if self.tip.is_empty() { "HIDWarp" } else { &self.tip });
        unsafe {
            Shell_NotifyIconW(NIM_ADD, &nid);
            nid.Anonymous.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
        }
    }

    fn remove_tray_icon(&mut self) {
        let nid = self.nid();
        unsafe { Shell_NotifyIconW(NIM_DELETE, &nid) };
        for (_, i) in self.icons.drain() {
            unsafe { DestroyIcon(i) };
        }
    }

    fn balloon(&self, title: &str, text: &str, warn: bool) {
        let mut nid = self.nid();
        nid.uFlags = NIF_INFO;
        copy_wide(&mut nid.szInfoTitle, title);
        copy_wide(&mut nid.szInfo, text);
        nid.dwInfoFlags = (if warn { NIIF_WARNING } else { NIIF_INFO }) | NIIF_NOSOUND;
        unsafe { Shell_NotifyIconW(NIM_MODIFY, &nid) };
    }

    fn mode(&self) -> Mode {
        self.snap.as_ref().map_or(Mode::Local, |s| s.mode)
    }

    fn connected(&self) -> bool {
        self.snap.as_ref().is_some_and(|s| matches!(s.conn, Conn::Connected { .. }))
    }

    fn device_name(&self) -> String {
        match self.snap.as_ref().map(|s| &s.conn) {
            Some(Conn::Connected { name, .. }) => name.clone(),
            _ => "HIDWarp".into(),
        }
    }

    /// Text for "where keys go", e.g. "Host 2 (laptop)".
    fn target_text(&self, p: u8) -> String {
        match self.snap.as_ref().and_then(|s| s.status.as_ref()) {
            Some(st) => match st.profiles.get(p as usize) {
                Some(pr) if !pr.label.is_empty() => format!("Host {} ({})", p + 1, pr.label),
                _ => format!("Host {}", p + 1),
            },
            None => format!("Host {}", p + 1),
        }
    }

    /// Recomputes icon, tooltip and overlay from the latest snapshot.
    fn refresh(&mut self) {
        let snap = self.snap.clone();
        let mode = self.mode();
        let ready = snap.as_ref().is_some_and(|s| s.target_ready);
        let look = if !self.connected() {
            Look::Offline
        } else {
            match mode {
                Mode::Local => Look::Local,
                Mode::Forward(p) => Look::Forward { profile: p, ready },
            }
        };
        let caps = snap.as_ref().and_then(|s| s.status.as_ref()).is_some_and(|s| s.leds & 2 != 0);
        let mut tip = match (&snap.as_ref().map(|s| &s.conn), mode) {
            (Some(Conn::Paused), _) => "HIDWarp: port released for other tools".to_string(),
            (Some(Conn::Searching(_)), _) | (None, _) => "HIDWarp: device not connected".to_string(),
            (_, Mode::Local) => "HIDWarp: keys stay on Windows".to_string(),
            (_, Mode::Forward(p)) => format!(
                "HIDWarp: typing on {}{}{}",
                self.target_text(p),
                if ready { "" } else { " (connecting…)" },
                if ready && caps { ", Caps Lock on" } else { "" }
            ),
        };
        if self.no_block {
            tip += " [test mode]";
        }
        if Some(look) != self.look || tip != self.tip {
            self.look = Some(look);
            self.tip = tip.clone();
            let mut nid = self.nid();
            nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
            nid.hIcon = self.icon(look);
            copy_wide(&mut nid.szTip, &tip);
            unsafe { Shell_NotifyIconW(NIM_MODIFY, &nid) };
        }

        // overlay: a banner on every switch, then the pill (or the banner, if it
        // is set to stay) while forwarding
        if mode != self.shown_mode {
            self.shown_mode = mode;
            if let Mode::Forward(p) = mode {
                sys::set_setting_u32("LastProfile", p as u32);
            }
            let text = match mode {
                Mode::Local => "Keys stay on Windows".to_string(),
                Mode::Forward(p) => format!("Typing on {}", self.target_text(p)),
            };
            overlay::show(self.overlay, &text, self.overlay_color(mode, true), true);
            self.flash_until = Some(Instant::now() + Duration::from_millis(1100));
            unsafe { SetTimer(self.hwnd, TIMER_FLASH, 1150, None) };
            return;
        }
        if self.flash_until.is_some_and(|t| Instant::now() < t) {
            return;
        }
        self.flash_until = None;
        match mode {
            Mode::Local => overlay::hide(self.overlay),
            Mode::Forward(p) => {
                let to = if self.keep_banner { "Typing on" } else { "→" };
                let text = if self.elevated_fg {
                    "Admin window has focus: keys stay here".to_string()
                } else if !ready {
                    format!("{to} {} · connecting…", self.target_text(p))
                } else {
                    format!("{to} {}{}", self.target_text(p), if caps { " · CAPS" } else { "" })
                };
                overlay::show(
                    self.overlay,
                    &text,
                    self.overlay_color(mode, ready && !self.elevated_fg),
                    self.keep_banner,
                );
            }
        }
    }

    fn overlay_color(&self, mode: Mode, strong: bool) -> (u8, u8, u8) {
        match mode {
            Mode::Local => (0x50, 0x55, 0x5C),
            Mode::Forward(p) if strong => icon::profile_color(p),
            Mode::Forward(_) => (0x6A, 0x6F, 0x76),
        }
    }

    fn drain_ui(&mut self) {
        while let Ok(ev) = self.ui_rx.try_recv() {
            match ev {
                UiEvent::State(s) => self.snap = Some(s),
                UiEvent::Notify { title, text, warn } => self.balloon(&title, &text, warn),
                UiEvent::Pair(p) => pair::on_event(p),
            }
        }
        self.refresh();
    }

    /// Safety checks while forwarding (every 200 ms).
    fn poll(&mut self) {
        if !matches!(self.mode(), Mode::Forward(_)) {
            self.secure = false;
            self.elevated_fg = false;
            return;
        }
        // Ctrl+Alt+Del, UAC prompt: the hook is blind there, held keys would stick
        let secure = sys::secure_desktop_active();
        if secure && !self.secure {
            logln!("secure desktop: releasing host keys");
            self.hook.release();
        }
        self.secure = secure;
        // an elevated window has focus: a non-elevated hook does not see its keys
        let el = !self.self_elevated && !secure && sys::foreground_elevated();
        if el != self.elevated_fg {
            self.elevated_fg = el;
            if el {
                logln!("elevated foreground window: forwarding paused");
                self.hook.release();
            }
            self.refresh();
        }
    }

    fn build_menu(&self) -> HMENU {
        let snap = self.snap.as_ref();
        let st = snap.and_then(|s| s.status.as_ref());
        let mode = self.mode();
        let connected = self.connected();
        unsafe {
            let m = CreatePopupMenu();
            let add = |menu: HMENU, flags: u32, id: usize, text: &str| {
                let w = wide(text);
                AppendMenuW(menu, flags, id, w.as_ptr());
            };
            let header = match snap.map(|s| &s.conn) {
                Some(Conn::Connected { port, fw, name }) => format!("{name} on {port} (fw {fw})"),
                Some(Conn::Paused) => "Port released for other tools".into(),
                Some(Conn::Searching(_)) => "Device not connected (details in the log)".into(),
                None => "Starting…".into(),
            };
            add(m, MF_STRING | MF_GRAYED, 0, &header);
            add(m, MF_SEPARATOR, 0, "");
            add(
                m,
                MF_STRING | if mode == Mode::Local { MF_CHECKED } else { 0 },
                CMD_LOCAL,
                "Keys stay on Windows\tRCtrl+0",
            );
            for p in 0..3u8 {
                let mut text = format!("&{}  ", p + 1);
                let mut usable = false;
                if let Some(st) = st {
                    text += &profile_text(st, p as usize);
                    usable = st.profiles.get(p as usize).is_some_and(|pr| pr.bonded);
                    if st.active == p && usable {
                        text += &format!(" ({})", link_text(st.link));
                    }
                } else {
                    text += "-";
                }
                text += &format!("\tRCtrl+{}", p + 1);
                let mut flags = MF_STRING;
                if mode == Mode::Forward(p) {
                    flags |= MF_CHECKED;
                }
                if !(usable && connected) {
                    flags |= MF_GRAYED;
                }
                add(m, flags, CMD_FORWARD + p as usize, &text);
            }
            add(m, MF_SEPARATOR, 0, "");
            let pairm = CreatePopupMenu();
            let unpairm = CreatePopupMenu();
            let mut any_bonded = false;
            for p in 0..3u8 {
                let name = st.map(|s| profile_text(s, p as usize)).unwrap_or_default();
                add(pairm, MF_STRING, CMD_PAIR + p as usize, &format!("Profile &{} ({name})…", p + 1));
                if st.is_some_and(|s| s.profiles.get(p as usize).is_some_and(|pr| pr.bonded)) {
                    any_bonded = true;
                    add(
                        unpairm,
                        MF_STRING,
                        CMD_UNPAIR + p as usize,
                        &format!("Profile &{} ({name})…", p + 1),
                    );
                }
            }
            let dis = if connected { 0 } else { MF_GRAYED };
            add(m, MF_POPUP | dis, pairm as usize, "&Pair a host");
            add(
                m,
                MF_POPUP | if connected && any_bonded { 0 } else { MF_GRAYED },
                unpairm as usize,
                "&Unpair",
            );
            add(m, MF_SEPARATOR, 0, "");
            let paused = snap.is_some_and(|s| s.conn == Conn::Paused);
            add(m, MF_STRING | if paused { MF_CHECKED } else { 0 }, CMD_PAUSE, "&Release port for the CLI");
            add(
                m,
                MF_STRING | if sys::autostart() { MF_CHECKED } else { 0 },
                CMD_AUTOSTART,
                "Start with &Windows",
            );
            add(
                m,
                MF_STRING | if self.keep_banner { MF_CHECKED } else { 0 },
                CMD_KEEP_BANNER,
                "&Keep banner while forwarding",
            );
            add(m, MF_STRING, CMD_LOG, "Open &log");
            add(m, MF_SEPARATOR, 0, "");
            add(m, MF_STRING, CMD_EXIT, "E&xit");
            m
        }
    }
}

/// Shows the tray menu and runs the chosen command. Runs outside any `APP` borrow: the
/// menu and message boxes are modal loops that re-enter the window procedure.
fn show_menu(hwnd: HWND) {
    let Some(menu) = with_app(|a| a.build_menu()) else { return };
    let cmd = unsafe {
        let mut pt = POINT::default();
        GetCursorPos(&mut pt);
        SetForegroundWindow(hwnd);
        let c = TrackPopupMenuEx(
            menu,
            TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
            pt.x,
            pt.y,
            hwnd,
            std::ptr::null(),
        );
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
        c as usize
    };
    run_command(hwnd, cmd);
}

fn run_command(hwnd: HWND, cmd: usize) {
    match cmd {
        0 => {}
        CMD_LOCAL => {
            with_app(|a| a.hook.set_mode(Mode::Local));
        }
        c if (CMD_FORWARD..CMD_FORWARD + 3).contains(&c) => {
            with_app(|a| a.hook.set_mode(Mode::Forward((c - CMD_FORWARD) as u8)));
        }
        c if (CMD_PAIR..CMD_PAIR + 3).contains(&c) => {
            let p = (c - CMD_PAIR) as u8;
            let info = with_app(|a| {
                let st = a.snap.as_ref().and_then(|s| s.status.clone());
                let pr = st.as_ref().and_then(|s| s.profiles.get(p as usize).cloned());
                let replaces =
                    pr.as_ref().filter(|x| x.bonded).map(|_| profile_text(st.as_ref().unwrap(), p as usize));
                let label = pr.map(|x| x.label).unwrap_or_default();
                (replaces, label, a.device_name(), a.tx.clone())
            });
            if let Some((replaces, label, name, tx)) = info {
                pair::open(p, replaces, label, name, tx);
            }
        }
        c if (CMD_UNPAIR..CMD_UNPAIR + 3).contains(&c) => {
            let p = (c - CMD_UNPAIR) as u8;
            let name = with_app(|a| {
                a.snap
                    .as_ref()
                    .and_then(|s| s.status.as_ref())
                    .map(|s| profile_text(s, p as usize))
                    .unwrap_or_default()
            })
            .unwrap_or_default();
            let q = format!(
                "Forget the host on profile {} ({name})?\n\nIt can no longer connect until it is paired again. Also remove \"HIDWarp\" from its Bluetooth settings.",
                p + 1
            );
            if message_box(&q, MB_YESNO | MB_ICONWARNING) == IDYES {
                with_app(|a| a.tx.send(Msg::Unpair(p)));
            }
        }
        CMD_PAUSE => {
            with_app(|a| {
                let paused = a.snap.as_ref().is_some_and(|s| s.conn == Conn::Paused);
                let _ = a.tx.send(Msg::Pause(!paused));
            });
        }
        CMD_AUTOSTART => {
            let on = !sys::autostart();
            if !sys::set_autostart(on) {
                message_box("Could not change the Windows startup entry.", MB_OK | MB_ICONERROR);
            }
        }
        CMD_KEEP_BANNER => {
            with_app(|a| {
                a.keep_banner = !a.keep_banner;
                sys::set_setting_u32("KeepBanner", a.keep_banner as u32);
                a.refresh();
            });
        }
        CMD_LOG => {
            let (op, path) = (wide("open"), wide(&sys::log_path().display().to_string()));
            unsafe {
                ShellExecuteW(
                    hwnd,
                    op.as_ptr(),
                    path.as_ptr(),
                    std::ptr::null(),
                    std::ptr::null(),
                    SW_SHOWNORMAL,
                )
            };
        }
        CMD_EXIT => shutdown(hwnd),
        _ => {}
    }
}

unsafe extern "system" fn main_proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    match msg {
        WM_TRAY => {
            match (lp & 0xFFFF) as u32 {
                WM_CONTEXTMENU => show_menu(hwnd),
                NIN_SELECT | NIN_KEYSELECT_ => {
                    with_app(|a| a.hook.toggle());
                }
                _ => {}
            }
            0
        }
        WM_UI => {
            with_app(|a| a.drain_ui());
            0
        }
        WM_TIMER => {
            match wp {
                TIMER_POLL => {
                    with_app(|a| a.poll());
                }
                TIMER_FLASH => {
                    unsafe { KillTimer(hwnd, TIMER_FLASH) };
                    with_app(|a| {
                        a.flash_until = None;
                        a.refresh();
                    });
                }
                _ => {}
            }
            0
        }
        WM_WTSSESSION_CHANGE => {
            if matches!(wp, WTS_SESSION_LOCK | WTS_CONSOLE_DISCONNECT | WTS_REMOTE_DISCONNECT) {
                logln!("session lock/disconnect ({wp}): going local");
                with_app(|a| a.hook.set_mode(Mode::Local));
            }
            0
        }
        WM_POWERBROADCAST => {
            if wp == PBT_APMSUSPEND {
                logln!("suspend: going local");
                with_app(|a| a.hook.set_mode(Mode::Local));
            }
            1
        }
        WM_CLOSE => {
            shutdown(hwnd);
            0
        }
        WM_QUERYENDSESSION => 1,
        WM_ENDSESSION => {
            if wp != 0 {
                shutdown(hwnd);
            }
            0
        }
        WM_DESTROY => {
            unsafe { PostQuitMessage(0) };
            0
        }
        _ => {
            let tc = with_app(|a| a.taskbar_created).unwrap_or(0);
            if msg == tc && tc != 0 {
                // Explorer restarted: the tray icon is gone
                with_app(|a| {
                    a.icons.clear();
                    a.add_tray_icon();
                });
                return 0;
            }
            unsafe { DefWindowProcW(hwnd, msg, wp, lp) }
        }
    }
}

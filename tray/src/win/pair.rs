//! The pairing dialog: label, countdown, passkey entry, result. Replaces `hidwarp pair`.

use std::cell::RefCell;
use std::ptr::null_mut;
use std::sync::mpsc::Sender;
use std::time::{Duration, Instant};

use windows_sys::Win32::Foundation::{HWND, LPARAM, LRESULT, RECT, WPARAM};
use windows_sys::Win32::Graphics::Gdi::{
    CLEARTYPE_QUALITY, COLOR_BTNFACE, CreateFontW, DeleteObject, FW_NORMAL, HBRUSH, HFONT,
};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::UI::HiDpi::GetDpiForSystem;
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{EnableWindow, SetFocus};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    AdjustWindowRectEx, BS_DEFPUSHBUTTON, BS_PUSHBUTTON, CW_USEDEFAULT, CreateWindowExW, DefWindowProcW,
    DestroyWindow, ES_AUTOHSCROLL, ES_NUMBER, GetDlgItem, GetSystemMetrics, GetWindowTextW, IDCANCEL, IDOK,
    KillTimer, RegisterClassExW, SM_CXSCREEN, SM_CYSCREEN, SW_HIDE, SW_SHOW, SWP_NOSIZE, SWP_NOZORDER,
    SendMessageW, SetForegroundWindow, SetTimer, SetWindowPos, SetWindowTextW, ShowWindow, WM_CLOSE,
    WM_COMMAND, WM_DESTROY, WM_SETFONT, WM_TIMER, WNDCLASSEXW, WS_BORDER, WS_CAPTION, WS_CHILD,
    WS_EX_CLIENTEDGE, WS_EX_CONTROLPARENT, WS_EX_TOPMOST, WS_OVERLAPPED, WS_SYSMENU, WS_TABSTOP, WS_VISIBLE,
};

use super::sys::wide;
use crate::worker::{Msg, PairEvent};

const ID_TEXT: i32 = 200;
const ID_LABEL_CAP: i32 = 201;
const ID_LABEL: i32 = 202;
const ID_PASS_CAP: i32 = 203;
const ID_PASS: i32 = 204;
const EM_LIMITTEXT: u32 = 0xC5;
const TIMER_TICK: usize = 1;
const TIMER_CLOSE: usize = 2;
const PAIR_SECS: u16 = 90;

#[derive(Debug, Clone, Copy, PartialEq)]
enum Stage {
    Setup,
    Waiting,
    Passkey,
    Done,
}

struct Pair {
    hwnd: HWND,
    profile: u8,
    device_name: String,
    tx: Sender<Msg>,
    stage: Stage,
    deadline: Instant,
    host: Option<String>,
    font: HFONT,
}

thread_local! {
    static PAIR: RefCell<Option<Pair>> = const { RefCell::new(None) };
}

/// The open dialog, for `IsDialogMessage` in the message loop.
pub fn hwnd() -> Option<HWND> {
    PAIR.with(|p| p.try_borrow().ok().and_then(|p| p.as_ref().map(|p| p.hwnd)))
}

fn dpi(v: i32) -> i32 {
    v * unsafe { GetDpiForSystem() } as i32 / 96
}

fn item(h: HWND, id: i32) -> HWND {
    unsafe { GetDlgItem(h, id) }
}

fn set_text(h: HWND, s: &str) {
    let w = wide(s);
    unsafe { SetWindowTextW(h, w.as_ptr()) };
}

fn get_text(h: HWND) -> String {
    let mut buf = [0u16; 64];
    let n = unsafe { GetWindowTextW(h, buf.as_mut_ptr(), buf.len() as i32) };
    String::from_utf16_lossy(&buf[..n.max(0) as usize])
}

/// Opens the dialog for `profile` (or brings the open one forward).
pub fn open(profile: u8, replaces: Option<String>, label: String, device_name: String, tx: Sender<Msg>) {
    if let Some(h) = hwnd() {
        unsafe { SetForegroundWindow(h) };
        return;
    }
    let class = wide("hidwarpPair");
    unsafe {
        let hinst = GetModuleHandleW(null_mut());
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            lpfnWndProc: Some(proc),
            hInstance: hinst,
            hbrBackground: (COLOR_BTNFACE + 1) as usize as HBRUSH,
            lpszClassName: class.as_ptr(),
            hCursor: windows_sys::Win32::UI::WindowsAndMessaging::LoadCursorW(
                null_mut(),
                windows_sys::Win32::UI::WindowsAndMessaging::IDC_ARROW,
            ),
            ..Default::default()
        };
        RegisterClassExW(&wc);
        let style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        let ex = WS_EX_CONTROLPARENT | WS_EX_TOPMOST;
        let mut rc = RECT { left: 0, top: 0, right: dpi(420), bottom: dpi(200) };
        AdjustWindowRectEx(&mut rc, style, 0, ex);
        let (w, h) = (rc.right - rc.left, rc.bottom - rc.top);
        let title = wide(&format!("HIDWarp: pair profile {}", profile + 1));
        let hwnd = CreateWindowExW(
            ex,
            class.as_ptr(),
            title.as_ptr(),
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            w,
            h,
            null_mut(),
            null_mut(),
            hinst,
            null_mut(),
        );
        let x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
        let y = (GetSystemMetrics(SM_CYSCREEN) - h) / 3;
        SetWindowPos(hwnd, null_mut(), x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);

        let face = wide("Segoe UI");
        let font = CreateFontW(
            -dpi(12),
            0,
            0,
            0,
            FW_NORMAL as i32,
            0,
            0,
            0,
            0,
            0,
            0,
            CLEARTYPE_QUALITY as u32,
            0,
            face.as_ptr(),
        );
        let child =
            |cls: &str, text: &str, style: u32, exs: u32, id: i32, x: i32, y: i32, cw: i32, ch: i32| {
                let (c, t) = (wide(cls), wide(text));
                let h = CreateWindowExW(
                    exs,
                    c.as_ptr(),
                    t.as_ptr(),
                    WS_CHILD | WS_VISIBLE | style,
                    dpi(x),
                    dpi(y),
                    dpi(cw),
                    dpi(ch),
                    hwnd,
                    id as usize as _,
                    hinst,
                    null_mut(),
                );
                SendMessageW(h, WM_SETFONT, font as usize, 1);
                h
            };
        let mut intro = format!("Pair a new host on profile {}.", profile + 1);
        if let Some(r) = replaces {
            intro += &format!(" This replaces {r}.");
        }
        intro += "\nEnter a name for it if you like, then click Start.";
        child("STATIC", &intro, 0, 0, ID_TEXT, 14, 12, 392, 64);
        child("STATIC", "Name for this host:", 0, 0, ID_LABEL_CAP, 14, 90, 150, 20);
        let le = child(
            "EDIT",
            &label,
            WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL as u32,
            WS_EX_CLIENTEDGE,
            ID_LABEL,
            170,
            86,
            236,
            24,
        );
        SendMessageW(le, EM_LIMITTEXT, 16, 0);
        child("STATIC", "Passkey shown on the host:", 0, 0, ID_PASS_CAP, 14, 122, 150, 20);
        let pe = child(
            "EDIT",
            "",
            WS_TABSTOP | WS_BORDER | ES_NUMBER as u32,
            WS_EX_CLIENTEDGE,
            ID_PASS,
            170,
            118,
            100,
            24,
        );
        SendMessageW(pe, EM_LIMITTEXT, 6, 0);
        EnableWindow(pe, 0);
        child("BUTTON", "Start", WS_TABSTOP | BS_DEFPUSHBUTTON as u32, 0, IDOK, 220, 160, 90, 28);
        child("BUTTON", "Cancel", WS_TABSTOP | BS_PUSHBUTTON as u32, 0, IDCANCEL, 316, 160, 90, 28);

        PAIR.with(|p| {
            *p.borrow_mut() = Some(Pair {
                hwnd,
                profile,
                device_name,
                tx,
                stage: Stage::Setup,
                deadline: Instant::now(),
                host: None,
                font,
            })
        });
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(le);
    }
}

/// Feeds a worker event into the dialog (ignored when it is closed).
pub fn on_event(ev: PairEvent) {
    let mut close_soon = None;
    PAIR.with(|p| {
        let Ok(mut p) = p.try_borrow_mut() else { return };
        let Some(p) = p.as_mut() else { return };
        let h = p.hwnd;
        match ev {
            PairEvent::Opened { secs, .. } => {
                p.stage = Stage::Waiting;
                p.deadline = Instant::now() + Duration::from_secs(secs as u64);
                unsafe { SetTimer(h, TIMER_TICK, 500, None) };
                p.refresh();
            }
            PairEvent::Connected(a) => {
                if p.stage == Stage::Waiting {
                    p.host = Some(a.to_string());
                    p.refresh();
                }
            }
            PairEvent::PasskeyRequest => {
                if matches!(p.stage, Stage::Waiting | Stage::Passkey) {
                    p.stage = Stage::Passkey;
                    p.refresh();
                    unsafe {
                        let pe = item(h, ID_PASS);
                        EnableWindow(pe, 1);
                        EnableWindow(item(h, IDOK), 1);
                        set_text(item(h, IDOK), "Send");
                        SetForegroundWindow(h);
                        SetFocus(pe);
                    }
                }
            }
            PairEvent::Done { ok, text } => {
                if p.stage == Stage::Setup {
                    // e.g. the device refused to open the window
                    set_text(item(h, ID_TEXT), &text);
                    return;
                }
                p.stage = Stage::Done;
                unsafe {
                    KillTimer(h, TIMER_TICK);
                    EnableWindow(item(h, ID_PASS), 0);
                    ShowWindow(item(h, IDOK), SW_HIDE);
                }
                set_text(item(h, IDCANCEL), "Close");
                let msg = if ok {
                    format!("{text}\nThe host reconnects on its own from now on. Tap Right Ctrl, or press Right Ctrl+{}, to type on it.", p.profile + 1)
                } else {
                    format!("{text}\nRemove \"{}\" from the host's Bluetooth list and try again.", p.device_name)
                };
                set_text(item(h, ID_TEXT), &msg);
                if ok {
                    close_soon = Some(h);
                }
            }
        }
    });
    if let Some(h) = close_soon {
        unsafe { SetTimer(h, TIMER_CLOSE, 6000, None) };
    }
}

impl Pair {
    fn refresh(&self) {
        let left = self.deadline.saturating_duration_since(Instant::now()).as_secs();
        let text = match self.stage {
            Stage::Waiting => {
                let mut t =
                    format!("On the host, open the Bluetooth settings and add \"{}\".", self.device_name);
                if let Some(a) = &self.host {
                    t += &format!("\nHost {a} connected, securing the link…");
                }
                t + &format!("\nThe pairing window closes in {left} s.")
            }
            Stage::Passkey => format!(
                "The host shows a 6-digit passkey. Type it below and press Enter.\nThe pairing window closes in {left} s."
            ),
            _ => return,
        };
        set_text(item(self.hwnd, ID_TEXT), &text);
    }

    /// OK / Enter.
    fn ok(&mut self) {
        let h = self.hwnd;
        match self.stage {
            Stage::Setup => {
                let label = get_text(item(h, ID_LABEL)).trim().to_string();
                let label = (!label.is_empty()).then_some(label);
                let _ = self.tx.send(Msg::Pair { profile: self.profile, timeout_s: PAIR_SECS, label });
                unsafe {
                    EnableWindow(item(h, ID_LABEL), 0);
                    EnableWindow(item(h, IDOK), 0);
                }
                set_text(item(h, ID_TEXT), "Opening the pairing window…");
            }
            Stage::Passkey => {
                let code = get_text(item(h, ID_PASS));
                match code.parse::<u32>() {
                    Ok(c) if code.len() == 6 => {
                        let _ = self.tx.send(Msg::Passkey(Some(c)));
                        unsafe {
                            EnableWindow(item(h, ID_PASS), 0);
                            EnableWindow(item(h, IDOK), 0);
                        }
                        set_text(item(h, ID_TEXT), "Passkey sent. Waiting for the host…");
                    }
                    _ => {
                        set_text(item(h, ID_TEXT), "The passkey has 6 digits. Type it below and press Enter.")
                    }
                }
            }
            Stage::Waiting | Stage::Done => {}
        }
    }

    /// Cancel / Esc / close box: stop pairing if it is running.
    fn cancel(&mut self) {
        match self.stage {
            Stage::Passkey => {
                let _ = self.tx.send(Msg::Passkey(None));
                let _ = self.tx.send(Msg::PairCancel);
            }
            Stage::Waiting => {
                let _ = self.tx.send(Msg::PairCancel);
            }
            Stage::Setup | Stage::Done => {}
        }
    }
}

unsafe extern "system" fn proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    let mut destroy = false;
    match msg {
        WM_COMMAND if (wp >> 16) & 0xFFFF == 0 => {
            // button click, or IDOK/IDCANCEL from Enter/Esc
            let id = (wp & 0xFFFF) as i32;
            PAIR.with(|p| {
                let Ok(mut p) = p.try_borrow_mut() else { return };
                let Some(p) = p.as_mut() else { return };
                if id == IDOK {
                    p.ok();
                } else if id == IDCANCEL {
                    p.cancel();
                    destroy = true;
                }
            });
        }
        WM_TIMER => {
            if wp == TIMER_CLOSE {
                destroy = true;
            } else {
                PAIR.with(|p| {
                    if let Ok(p) = p.try_borrow()
                        && let Some(p) = p.as_ref()
                    {
                        p.refresh();
                    }
                });
            }
        }
        WM_CLOSE => {
            PAIR.with(|p| {
                if let Ok(mut p) = p.try_borrow_mut()
                    && let Some(p) = p.as_mut()
                {
                    p.cancel();
                }
            });
            destroy = true;
        }
        WM_DESTROY => {
            let font = PAIR.with(|p| p.borrow_mut().take().map(|p| p.font));
            if let Some(f) = font {
                unsafe { DeleteObject(f) };
            }
            return 0;
        }
        _ => return unsafe { DefWindowProcW(hwnd, msg, wp, lp) },
    }
    if destroy {
        unsafe {
            KillTimer(hwnd, TIMER_TICK);
            KillTimer(hwnd, TIMER_CLOSE);
            DestroyWindow(hwnd);
        }
    }
    0
}

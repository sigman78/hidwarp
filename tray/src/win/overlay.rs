//! Always-on-top, click-through indicator. While forwarding, a small pill at the top of the
//! active monitor says where the keys go. On every switch it briefly shows a large banner,
//! which can be set to stay in place of the pill.

use std::cell::RefCell;
use std::ptr::null_mut;

use windows_sys::Win32::Foundation::{COLORREF, HWND, LPARAM, LRESULT, RECT, SIZE, WPARAM};
use windows_sys::Win32::Graphics::Gdi::{
    BeginPaint, CLEARTYPE_QUALITY, CreateFontW, CreateRoundRectRgn, CreateSolidBrush, DT_CENTER,
    DT_SINGLELINE, DT_VCENTER, DeleteObject, DrawTextW, EndPaint, FW_SEMIBOLD, FillRect, GetDC,
    GetMonitorInfoW, GetTextExtentPoint32W, HFONT, InvalidateRect, MONITOR_DEFAULTTOPRIMARY, MONITORINFO,
    MonitorFromWindow, PAINTSTRUCT, ReleaseDC, SelectObject, SetBkMode, SetTextColor, SetWindowRgn,
    TRANSPARENT,
};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::UI::HiDpi::GetDpiForSystem;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CreateWindowExW, DefWindowProcW, GetForegroundWindow, HWND_TOPMOST, LWA_ALPHA, RegisterClassExW, SW_HIDE,
    SW_SHOWNOACTIVATE, SWP_NOACTIVATE, SetLayeredWindowAttributes, SetWindowPos, ShowWindow, WM_PAINT,
    WNDCLASSEXW, WS_EX_LAYERED, WS_EX_NOACTIVATE, WS_EX_TOOLWINDOW, WS_EX_TOPMOST, WS_EX_TRANSPARENT,
    WS_POPUP,
};

use super::sys::wide;

struct Ov {
    text: Vec<u16>,
    bg: COLORREF,
    big: bool,
    font_big: HFONT,
    font_small: HFONT,
}

thread_local! {
    static OV: RefCell<Option<Ov>> = const { RefCell::new(None) };
}

fn dpi(v: i32) -> i32 {
    v * unsafe { GetDpiForSystem() } as i32 / 96
}

pub fn rgb(c: (u8, u8, u8)) -> COLORREF {
    c.0 as u32 | (c.1 as u32) << 8 | (c.2 as u32) << 16
}

fn font(px: i32) -> HFONT {
    let face = wide("Segoe UI");
    unsafe {
        CreateFontW(
            -dpi(px),
            0,
            0,
            0,
            FW_SEMIBOLD as i32,
            0,
            0,
            0,
            0,
            0,
            0,
            CLEARTYPE_QUALITY as u32,
            0,
            face.as_ptr(),
        )
    }
}

pub fn create() -> HWND {
    let class = wide("hidwarpOverlay");
    unsafe {
        let hinst = GetModuleHandleW(null_mut());
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            lpfnWndProc: Some(proc),
            hInstance: hinst,
            lpszClassName: class.as_ptr(),
            ..Default::default()
        };
        RegisterClassExW(&wc);
        let hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            class.as_ptr(),
            class.as_ptr(),
            WS_POPUP,
            0,
            0,
            10,
            10,
            null_mut(),
            null_mut(),
            hinst,
            null_mut(),
        );
        SetLayeredWindowAttributes(hwnd, 0, 225, LWA_ALPHA);
        OV.with(|o| {
            *o.borrow_mut() =
                Some(Ov { text: Vec::new(), bg: 0, big: false, font_big: font(26), font_small: font(13) })
        });
        hwnd
    }
}

/// Shows `text` on a `bg` background: as a large banner (`big`) or the small pill.
pub fn show(hwnd: HWND, text: &str, bg: (u8, u8, u8), big: bool) {
    let w16: Vec<u16> = text.encode_utf16().collect();
    let Some(font) = OV.with(|o| {
        let mut o = o.borrow_mut();
        let o = o.as_mut()?;
        o.text = w16.clone();
        o.bg = rgb(bg);
        o.big = big;
        Some(if big { o.font_big } else { o.font_small })
    }) else {
        return;
    };
    unsafe {
        // measure the text
        let dc = GetDC(hwnd);
        let old = SelectObject(dc, font);
        let mut sz = SIZE::default();
        GetTextExtentPoint32W(dc, w16.as_ptr(), w16.len() as i32, &mut sz);
        SelectObject(dc, old);
        ReleaseDC(hwnd, dc);
        let pad = if big { dpi(28) } else { dpi(12) };
        let w = sz.cx + 2 * pad;
        let h = sz.cy + if big { dpi(24) } else { dpi(8) };

        // top centre of the monitor the user is looking at
        let mon = MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY);
        let mut mi = MONITORINFO { cbSize: std::mem::size_of::<MONITORINFO>() as u32, ..Default::default() };
        GetMonitorInfoW(mon, &mut mi);
        let wa = mi.rcWork;
        let x = wa.left + (wa.right - wa.left - w) / 2;
        // banner: centred 1/6 of the work-area height above the bottom edge; pill: at the top
        let y = if big { wa.bottom - (wa.bottom - wa.top) / 6 - h / 2 } else { wa.top + dpi(6) };

        let r = if big { dpi(16) } else { h };
        SetWindowRgn(hwnd, CreateRoundRectRgn(0, 0, w + 1, h + 1, r, r), 0);
        SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
        InvalidateRect(hwnd, std::ptr::null(), 1);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }
}

pub fn hide(hwnd: HWND) {
    unsafe { ShowWindow(hwnd, SW_HIDE) };
}

unsafe extern "system" fn proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    if msg != WM_PAINT {
        return unsafe { DefWindowProcW(hwnd, msg, wp, lp) };
    }
    unsafe {
        let mut ps = PAINTSTRUCT::default();
        let dc = BeginPaint(hwnd, &mut ps);
        OV.with(|o| {
            let Ok(o) = o.try_borrow() else { return };
            let Some(o) = o.as_ref() else { return };
            if o.text.is_empty() {
                return; // (DrawTextW reads the pointer even for an empty string)
            }
            let mut rc = RECT::default();
            windows_sys::Win32::UI::WindowsAndMessaging::GetClientRect(hwnd, &mut rc);
            let br = CreateSolidBrush(o.bg);
            FillRect(dc, &rc, br);
            DeleteObject(br);
            SetBkMode(dc, TRANSPARENT as i32);
            SetTextColor(dc, 0x00FF_FFFF);
            let old = SelectObject(dc, if o.big { o.font_big } else { o.font_small });
            DrawTextW(
                dc,
                o.text.as_ptr(),
                o.text.len() as i32,
                &mut rc,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE,
            );
            SelectObject(dc, old);
        });
        EndPaint(hwnd, &ps);
    }
    0
}

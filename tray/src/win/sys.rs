//! Small Win32 helpers: strings, registry, Caps Lock, desktop and elevation checks, icons.

use std::ffi::c_void;
use std::path::PathBuf;
use std::ptr::{null, null_mut};

use windows_sys::Win32::Foundation::{CloseHandle, HANDLE, HWND};
use windows_sys::Win32::Graphics::Gdi::{
    BI_RGB, BITMAPINFO, BITMAPINFOHEADER, CreateBitmap, CreateDIBSection, DIB_RGB_COLORS, DeleteObject,
};
use windows_sys::Win32::Security::{GetTokenInformation, TOKEN_ELEVATION, TOKEN_QUERY, TokenElevation};
use windows_sys::Win32::System::LibraryLoader::GetModuleFileNameW;
use windows_sys::Win32::System::Registry::{
    HKEY_CURRENT_USER, REG_DWORD, REG_SZ, RRF_RT_REG_DWORD, RRF_RT_REG_SZ, RegDeleteKeyValueW, RegGetValueW,
    RegSetKeyValueW,
};
use windows_sys::Win32::System::StationsAndDesktops::{
    CloseDesktop, DESKTOP_SWITCHDESKTOP, OpenInputDesktop,
};
use windows_sys::Win32::System::Threading::{
    GetCurrentProcess, OpenProcess, OpenProcessToken, PROCESS_QUERY_LIMITED_INFORMATION,
};
use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
    GetKeyState, INPUT, INPUT_KEYBOARD, KEYEVENTF_KEYUP, SendInput, VK_CAPITAL,
};
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CreateIconIndirect, GetForegroundWindow, GetWindowThreadProcessId, HICON, ICONINFO,
};

use crate::icon::Canvas;

/// `dwExtraInfo` marker on input this app injects (the hook passes all injected input anyway).
pub const INJECT_MARK: usize = 0x626C_6B62; // "blkb"

pub fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

/// Copies `s` into a fixed UTF-16 buffer, truncated, NUL-terminated.
pub fn copy_wide(dst: &mut [u16], s: &str) {
    let mut n = 0;
    for (i, c) in s.encode_utf16().take(dst.len() - 1).enumerate() {
        dst[i] = c;
        n = i + 1;
    }
    dst[n] = 0;
}

// ------------------------------------------------------------------ registry (HKCU)

const SETTINGS_KEY: &str = r"Software\hidwarp\tray";
const RUN_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Run";
const RUN_VALUE: &str = "hidwarp-tray";

fn reg_get_string(key: &str, value: &str) -> Option<String> {
    let (k, v) = (wide(key), wide(value));
    let mut buf = [0u16; 1024];
    let mut len = (buf.len() * 2) as u32;
    let r = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            k.as_ptr(),
            v.as_ptr(),
            RRF_RT_REG_SZ,
            null_mut(),
            buf.as_mut_ptr() as *mut c_void,
            &mut len,
        )
    };
    if r != 0 {
        return None;
    }
    let n = (len as usize / 2).saturating_sub(1);
    Some(String::from_utf16_lossy(&buf[..n]))
}

fn reg_set_string(key: &str, value: &str, data: &str) -> bool {
    let (k, v, d) = (wide(key), wide(value), wide(data));
    unsafe {
        RegSetKeyValueW(
            HKEY_CURRENT_USER,
            k.as_ptr(),
            v.as_ptr(),
            REG_SZ,
            d.as_ptr() as *const c_void,
            (d.len() * 2) as u32,
        ) == 0
    }
}

fn reg_delete(key: &str, value: &str) {
    let (k, v) = (wide(key), wide(value));
    unsafe { RegDeleteKeyValueW(HKEY_CURRENT_USER, k.as_ptr(), v.as_ptr()) };
}

pub fn setting_u32(name: &str) -> Option<u32> {
    let (k, v) = (wide(SETTINGS_KEY), wide(name));
    let mut val = 0u32;
    let mut len = 4u32;
    let r = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            k.as_ptr(),
            v.as_ptr(),
            RRF_RT_REG_DWORD,
            null_mut(),
            &mut val as *mut u32 as *mut c_void,
            &mut len,
        )
    };
    (r == 0).then_some(val)
}

pub fn set_setting_u32(name: &str, val: u32) {
    let (k, v) = (wide(SETTINGS_KEY), wide(name));
    unsafe {
        RegSetKeyValueW(
            HKEY_CURRENT_USER,
            k.as_ptr(),
            v.as_ptr(),
            REG_DWORD,
            &val as *const u32 as *const c_void,
            4,
        )
    };
}

pub fn set_setting_string(name: &str, val: &str) {
    reg_set_string(SETTINGS_KEY, name, val);
}

pub fn setting_string(name: &str) -> Option<String> {
    reg_get_string(SETTINGS_KEY, name).filter(|s| !s.is_empty())
}

pub fn exe_path() -> PathBuf {
    let mut buf = [0u16; 1024];
    let n = unsafe { GetModuleFileNameW(null_mut(), buf.as_mut_ptr(), buf.len() as u32) };
    PathBuf::from(String::from_utf16_lossy(&buf[..n as usize]))
}

fn run_command() -> String {
    format!("\"{}\"", exe_path().display())
}

/// Whether "Start with Windows" points at this executable.
pub fn autostart() -> bool {
    reg_get_string(RUN_KEY, RUN_VALUE).is_some_and(|v| v.eq_ignore_ascii_case(&run_command()))
}

pub fn set_autostart(on: bool) -> bool {
    if on {
        reg_set_string(RUN_KEY, RUN_VALUE, &run_command())
    } else {
        reg_delete(RUN_KEY, RUN_VALUE);
        true
    }
}

pub fn log_path() -> PathBuf {
    let base = std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(std::env::temp_dir);
    base.join("hidwarp").join("tray.log")
}

// ------------------------------------------------------------------ keyboard

pub fn caps_lock() -> bool {
    unsafe { GetKeyState(VK_CAPITAL as i32) & 1 != 0 }
}

/// Toggles Windows' Caps Lock (and with it the keyboard LED) to `on`.
pub fn set_caps_lock(on: bool) {
    if caps_lock() == on {
        return;
    }
    let mut inputs: [INPUT; 2] = Default::default();
    for (i, up) in [false, true].into_iter().enumerate() {
        inputs[i].r#type = INPUT_KEYBOARD;
        inputs[i].Anonymous.ki.wVk = VK_CAPITAL;
        inputs[i].Anonymous.ki.wScan = 0x3A;
        inputs[i].Anonymous.ki.dwFlags = if up { KEYEVENTF_KEYUP } else { 0 };
        inputs[i].Anonymous.ki.dwExtraInfo = INJECT_MARK;
    }
    unsafe { SendInput(2, inputs.as_ptr(), std::mem::size_of::<INPUT>() as i32) };
}

// ------------------------------------------------------------------ desktop, elevation

/// True when the input desktop is not ours: Ctrl+Alt+Del screen, UAC prompt, lock screen.
/// The hook sees no keys there, so key-ups of held keys never arrive.
pub fn secure_desktop_active() -> bool {
    unsafe {
        let d = OpenInputDesktop(0, 0, DESKTOP_SWITCHDESKTOP);
        if d.is_null() {
            return true;
        }
        CloseDesktop(d);
        false
    }
}

fn token_elevated(process: HANDLE) -> Option<bool> {
    unsafe {
        let mut tok: HANDLE = null_mut();
        if OpenProcessToken(process, TOKEN_QUERY, &mut tok) == 0 {
            return None;
        }
        let mut el = TOKEN_ELEVATION::default();
        let mut len = 0u32;
        let ok = GetTokenInformation(
            tok,
            TokenElevation,
            &mut el as *mut _ as *mut c_void,
            std::mem::size_of::<TOKEN_ELEVATION>() as u32,
            &mut len,
        );
        CloseHandle(tok);
        (ok != 0).then_some(el.TokenIsElevated != 0)
    }
}

pub fn self_elevated() -> bool {
    token_elevated(unsafe { GetCurrentProcess() }).unwrap_or(false)
}

/// True when the foreground window belongs to an elevated process. A non-elevated hook
/// does not see keys typed into such a window (UIPI).
pub fn foreground_elevated() -> bool {
    unsafe {
        let w: HWND = GetForegroundWindow();
        if w.is_null() {
            return false;
        }
        let mut pid = 0u32;
        GetWindowThreadProcessId(w, &mut pid);
        if pid == 0 {
            return false;
        }
        let h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if h.is_null() {
            return false;
        }
        let r = token_elevated(h);
        CloseHandle(h);
        r.unwrap_or(false)
    }
}

// ------------------------------------------------------------------ icons

/// Builds an icon from an RGBA canvas (32-bit with alpha).
pub fn make_icon(c: &Canvas) -> HICON {
    let n = c.size as i32;
    unsafe {
        let bi = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: n,
                biHeight: -n, // top-down
                biPlanes: 1,
                biBitCount: 32,
                biCompression: BI_RGB,
                ..Default::default()
            },
            ..Default::default()
        };
        let mut bits: *mut c_void = null_mut();
        let color = CreateDIBSection(null_mut(), &bi, DIB_RGB_COLORS, &mut bits, null_mut(), 0);
        if color.is_null() || bits.is_null() {
            return null_mut();
        }
        let dst = std::slice::from_raw_parts_mut(bits as *mut u8, c.px.len());
        for (d, s) in dst.as_chunks_mut::<4>().0.iter_mut().zip(c.px.as_chunks::<4>().0) {
            d.copy_from_slice(&[s[2], s[1], s[0], s[3]]); // BGRA
        }
        let mask = CreateBitmap(n, n, 1, 1, null());
        let info = ICONINFO { fIcon: 1, xHotspot: 0, yHotspot: 0, hbmMask: mask, hbmColor: color };
        let icon = CreateIconIndirect(&info);
        DeleteObject(color);
        DeleteObject(mask);
        icon
    }
}

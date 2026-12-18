//! Windows serial port with overlapped I/O.
//!
//! `serialport` opens COM ports for synchronous I/O. Windows serialises synchronous I/O on a
//! file object, so a `ReadFile` waiting in the reader thread holds up every `WriteFile` from
//! another thread until the read times out. That measured 88 ms average (250 ms worst) per
//! ping on the ESP32-C6 USB Serial/JTAG port. Overlapped I/O lets one read and one write
//! run at the same time on the same handle.
//!
//! The port is set up like `serialport` does it (8N1, no flow control, DTR and RTS
//! disabled), so opening it does not reset the ESP32.

use std::io::{self, Read, Write};
use std::ptr::{null, null_mut};
use std::sync::Arc;
use std::time::Duration;

use windows_sys::Win32::Devices::Communication::{
    COMMTIMEOUTS, DCB, GetCommState, NOPARITY, ONESTOPBIT, SetCommState, SetCommTimeouts,
};
use windows_sys::Win32::Foundation::{
    CloseHandle, ERROR_IO_PENDING, GENERIC_READ, GENERIC_WRITE, GetLastError, HANDLE,
    INVALID_HANDLE_VALUE,
};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, FILE_FLAG_OVERLAPPED, OPEN_EXISTING, ReadFile, WriteFile,
};
use windows_sys::Win32::System::IO::{GetOverlappedResult, OVERLAPPED};
use windows_sys::Win32::System::Threading::CreateEventW;

struct Handle(HANDLE);

// SAFETY: a file handle may be used from any thread; overlapped calls on it are thread-safe.
unsafe impl Send for Handle {}
unsafe impl Sync for Handle {}

impl Drop for Handle {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

/// One user of the port. Clones share the handle; each has its own completion event, so a
/// reader and a writer can wait at the same time.
pub struct Port {
    file: Arc<Handle>,
    event: Handle,
}

fn last_err() -> io::Error {
    io::Error::last_os_error()
}

fn new_event() -> io::Result<Handle> {
    let e = unsafe { CreateEventW(null(), 1, 0, null()) };
    if e.is_null() { Err(last_err()) } else { Ok(Handle(e)) }
}

impl Port {
    /// Opens `COMx` (or a full `\\.\` path). A read returns as soon as any byte arrives, or
    /// with `TimedOut` after `read_timeout`.
    pub fn open(path: &str, read_timeout: Duration) -> io::Result<Port> {
        let full = if path.starts_with('\\') { path.to_string() } else { format!(r"\\.\{path}") };
        let name: Vec<u16> = full.encode_utf16().chain(Some(0)).collect();
        let h = unsafe {
            CreateFileW(
                name.as_ptr(),
                GENERIC_READ | GENERIC_WRITE,
                0, // exclusive
                null(),
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED,
                null_mut(),
            )
        };
        if h == INVALID_HANDLE_VALUE {
            return Err(last_err());
        }
        let file = Handle(h);

        let mut dcb = DCB { DCBlength: std::mem::size_of::<DCB>() as u32, ..Default::default() };
        if unsafe { GetCommState(h, &mut dcb) } == 0 {
            return Err(last_err());
        }
        dcb.BaudRate = 115_200; // ignored by USB CDC, but must be valid
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        // fBinary = 1; parity check, CTS/DSR flow, DSR sensitivity, XON/XOFF, error char,
        // null stripping, abort-on-error all off; DTR and RTS control = disabled.
        // Keep only fTXContinueOnXoff (bit 7) from the current state.
        dcb._bitfield = (dcb._bitfield & (1 << 7)) | 1;
        dcb.XonChar = 17;
        dcb.XoffChar = 19;
        dcb.ErrorChar = 0;
        dcb.EofChar = 26;
        if unsafe { SetCommState(h, &dcb) } == 0 {
            return Err(last_err());
        }
        let ms = read_timeout.as_millis().clamp(1, u32::MAX as u128 - 1) as u32;
        let t = COMMTIMEOUTS {
            ReadIntervalTimeout: u32::MAX,
            ReadTotalTimeoutMultiplier: u32::MAX,
            ReadTotalTimeoutConstant: ms,
            WriteTotalTimeoutMultiplier: 0,
            WriteTotalTimeoutConstant: 1000,
        };
        if unsafe { SetCommTimeouts(h, &t) } == 0 {
            return Err(last_err());
        }
        Ok(Port { file: Arc::new(file), event: new_event()? })
    }

    pub fn try_clone(&self) -> io::Result<Port> {
        Ok(Port { file: self.file.clone(), event: new_event()? })
    }

    /// Starts an overlapped operation and waits for it.
    fn wait(&self, ov: &mut OVERLAPPED, started: i32) -> io::Result<u32> {
        if started == 0 {
            let e = unsafe { GetLastError() };
            if e != ERROR_IO_PENDING {
                return Err(io::Error::from_raw_os_error(e as i32));
            }
        }
        let mut n = 0u32;
        if unsafe { GetOverlappedResult(self.file.0, ov, &mut n, 1) } == 0 {
            return Err(last_err());
        }
        Ok(n)
    }
}

impl Read for Port {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let mut ov = OVERLAPPED { hEvent: self.event.0, ..Default::default() };
        let len = buf.len().min(u32::MAX as usize) as u32;
        let r = unsafe { ReadFile(self.file.0, buf.as_mut_ptr(), len, null_mut(), &mut ov) };
        match self.wait(&mut ov, r)? {
            0 => Err(io::Error::new(io::ErrorKind::TimedOut, "read timed out")),
            n => Ok(n as usize),
        }
    }
}

impl Write for Port {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        let mut ov = OVERLAPPED { hEvent: self.event.0, ..Default::default() };
        let len = buf.len().min(u32::MAX as usize) as u32;
        let r = unsafe { WriteFile(self.file.0, buf.as_ptr(), len, null_mut(), &mut ov) };
        match self.wait(&mut ov, r)? {
            0 if !buf.is_empty() => Err(io::Error::new(io::ErrorKind::TimedOut, "write timed out")),
            n => Ok(n as usize),
        }
    }

    /// Writes complete when the driver has taken the data; nothing to flush.
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

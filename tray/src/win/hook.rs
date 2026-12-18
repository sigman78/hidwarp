//! The keyboard hook thread. It owns the routing [`Engine`] and is the single authority for
//! the mode: the UI and the worker ask for mode changes with thread messages, and every
//! change reaches the worker through the same channel as the key reports, in order.
//!
//! The hook callback does no I/O. It maps the key, asks the engine, queues the actions for
//! the worker and returns, so Windows never removes the hook for being slow.

use std::cell::RefCell;
use std::ptr::null_mut;
use std::sync::mpsc::{self, Sender};
use std::thread::{self, JoinHandle};

use anyhow::{Result, anyhow};
use windows_sys::Win32::Foundation::{LPARAM, LRESULT, WPARAM};
use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
use windows_sys::Win32::System::Threading::GetCurrentThreadId;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    CallNextHookEx, GetMessageW, HC_ACTION, KBDLLHOOKSTRUCT, LLKHF_EXTENDED, LLKHF_INJECTED, MSG,
    PM_NOREMOVE, PeekMessageW, PostThreadMessageW, SetWindowsHookExW, UnhookWindowsHookEx, WH_KEYBOARD_LL,
    WM_APP, WM_KEYDOWN, WM_SYSKEYDOWN,
};

use crate::engine::{Action, Engine, Mode};
use crate::logln;
use crate::scancode;
use crate::worker::Msg;

const WM_SET_MODE: u32 = WM_APP + 1;
const WM_TOGGLE: u32 = WM_APP + 2;
const WM_RELEASE: u32 = WM_APP + 3;
const WM_EXIT: u32 = WM_APP + 4;

pub struct Options {
    /// Never swallow keys (they reach Windows *and* the host). For safe testing.
    pub no_block: bool,
    /// Log every key event with its mapping and verdict.
    pub dump: bool,
    /// Test aid: treat injected input (except this app's own) like physical keys.
    pub accept_injected: bool,
}

struct State {
    engine: Engine,
    tx: Sender<Msg>,
    opts: Options,
    /// The worker is gone: pass everything through.
    dead: bool,
}

thread_local! {
    static STATE: RefCell<Option<State>> = const { RefCell::new(None) };
}

/// Handle to the running hook thread; all methods are cheap and callable from any thread.
#[derive(Clone, Copy)]
pub struct HookRef {
    tid: u32,
}

impl HookRef {
    fn post(&self, msg: u32, wp: usize) {
        unsafe { PostThreadMessageW(self.tid, msg, wp, 0) };
    }
    pub fn set_mode(&self, m: Mode) {
        let code = match m {
            Mode::Local => 0,
            Mode::Forward(p) => 1 + p as usize,
        };
        self.post(WM_SET_MODE, code);
    }
    pub fn toggle(&self) {
        self.post(WM_TOGGLE, 0);
    }
    /// Drop the keys held on the host (their key-ups will not arrive).
    pub fn release(&self) {
        self.post(WM_RELEASE, 0);
    }
    /// Go local, tell the worker to quit, unhook and end the thread.
    pub fn exit(&self) {
        self.post(WM_EXIT, 0);
    }
}

pub fn spawn(tx: Sender<Msg>, last: u8, opts: Options) -> Result<(HookRef, JoinHandle<()>)> {
    let (ready_tx, ready_rx) = mpsc::channel();
    let join = thread::Builder::new().name("hidwarp-hook".into()).spawn(move || {
        unsafe {
            // make sure this thread has a message queue before anyone posts to it
            let mut msg = MSG::default();
            PeekMessageW(&mut msg, null_mut(), 0, 0, PM_NOREMOVE);
        }
        STATE.with(|s| *s.borrow_mut() = Some(State { engine: Engine::new(3, last), tx, opts, dead: false }));
        let hook =
            unsafe { SetWindowsHookExW(WH_KEYBOARD_LL, Some(hook_proc), GetModuleHandleW(null_mut()), 0) };
        if hook.is_null() {
            let _ =
                ready_tx.send(Err(anyhow!("SetWindowsHookEx failed: {}", std::io::Error::last_os_error())));
            return;
        }
        let _ = ready_tx.send(Ok(unsafe { GetCurrentThreadId() }));
        let mut msg = MSG::default();
        while unsafe { GetMessageW(&mut msg, null_mut(), 0, 0) } > 0 {
            let done = STATE.with(|s| {
                let mut s = s.borrow_mut();
                let st = s.as_mut().unwrap();
                let acts = match msg.message {
                    WM_SET_MODE => st.engine.set_mode(match msg.wParam {
                        0 => Mode::Local,
                        n => Mode::Forward((n - 1) as u8),
                    }),
                    WM_TOGGLE => st.engine.toggle(),
                    WM_RELEASE => st.engine.release_remote(),
                    WM_EXIT => {
                        let a = st.engine.set_mode(Mode::Local);
                        st.dispatch(a);
                        let _ = st.tx.send(Msg::Quit);
                        return true;
                    }
                    _ => Vec::new(),
                };
                st.dispatch(acts);
                false
            });
            if done {
                break;
            }
        }
        unsafe { UnhookWindowsHookEx(hook) };
        logln!("hook removed");
    })?;
    let tid = ready_rx.recv().map_err(|_| anyhow!("hook thread died"))??;
    Ok((HookRef { tid }, join))
}

impl State {
    fn dispatch(&mut self, actions: Vec<Action>) {
        for a in actions {
            let m = match a {
                Action::Report(r) => Msg::Report(r),
                Action::Consumer(u) => Msg::Consumer(u),
                Action::ModeChanged { from, to } => Msg::ModeChanged { from, to },
                Action::ReleaseAll => Msg::ReleaseAll,
            };
            if self.tx.send(m).is_err() && !self.dead {
                // never keep swallowing keys that nobody forwards
                self.dead = true;
                self.engine.set_mode(Mode::Local);
                logln!("worker gone: hook passes all keys through");
            }
        }
    }
}

unsafe extern "system" fn hook_proc(code: i32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    if code == HC_ACTION as i32 {
        let k = unsafe { &*(lp as *const KBDLLHOOKSTRUCT) };
        // Injected input (ours, on-screen keyboards, remote tools) always stays local.
        let injected = k.flags & LLKHF_INJECTED != 0;
        let accept = injected
            && k.dwExtraInfo != super::sys::INJECT_MARK
            && STATE
                .with(|s| s.try_borrow().is_ok_and(|s| s.as_ref().is_some_and(|s| s.opts.accept_injected)));
        if !injected || accept {
            let down = wp == WM_KEYDOWN as usize || wp == WM_SYSKEYDOWN as usize;
            let key = scancode::map(k.scanCode, k.flags & LLKHF_EXTENDED != 0, k.vkCode);
            let block = STATE.with(|s| {
                let Ok(mut s) = s.try_borrow_mut() else { return false };
                let Some(st) = s.as_mut() else { return false };
                if st.dead {
                    return false;
                }
                let v = st.engine.key(key, down, k.time);
                if st.opts.dump {
                    logln!(
                        "key vk={:02X} scan={:03X} fl={:02X} {} {:?} -> block={} {:?}",
                        k.vkCode,
                        k.scanCode,
                        k.flags,
                        if down { "down" } else { "up  " },
                        key,
                        v.block,
                        v.actions
                    );
                }
                st.dispatch(v.actions);
                v.block && !st.opts.no_block && !st.dead
            });
            if block {
                return 1;
            }
        }
    }
    unsafe { CallNextHookEx(null_mut(), code, wp, lp) }
}

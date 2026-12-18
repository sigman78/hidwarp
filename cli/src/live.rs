//! `blekbd live`: forwards this terminal's keystrokes to the active host.
//! Terminals report key presses (not releases) and fold some keys together, so this is a
//! testing aid; the Windows capture app will use real key-down/key-up events instead.

use std::time::Duration;

use anyhow::Result;
use crossterm::event::{self, Event as TEvent, KeyCode, KeyEvent, KeyEventKind, KeyModifiers};
use crossterm::terminal;

use blekbd::device::Device;
use blekbd::keys::{self, MOD_LALT, MOD_LCTRL, MOD_LSHIFT};

fn map(k: &KeyEvent) -> Option<[u8; 8]> {
    let mut mods = 0u8;
    if k.modifiers.contains(KeyModifiers::CONTROL) {
        mods |= MOD_LCTRL;
    }
    if k.modifiers.contains(KeyModifiers::ALT) {
        mods |= MOD_LALT;
    }
    if k.modifiers.contains(KeyModifiers::SHIFT) {
        mods |= MOD_LSHIFT;
    }
    let usage = match k.code {
        KeyCode::Char(c) => {
            let (u, shift) = keys::char_to_key(c)?;
            if shift {
                mods |= MOD_LSHIFT;
            }
            u
        }
        KeyCode::Enter => 0x28,
        KeyCode::Esc => 0x29,
        KeyCode::Backspace => 0x2A,
        KeyCode::Tab => 0x2B,
        KeyCode::BackTab => {
            mods |= MOD_LSHIFT;
            0x2B
        }
        KeyCode::F(n) if (1..=12).contains(&n) => 0x3A + n - 1,
        KeyCode::Insert => 0x49,
        KeyCode::Home => 0x4A,
        KeyCode::PageUp => 0x4B,
        KeyCode::Delete => 0x4C,
        KeyCode::End => 0x4D,
        KeyCode::PageDown => 0x4E,
        KeyCode::Right => 0x4F,
        KeyCode::Left => 0x50,
        KeyCode::Down => 0x51,
        KeyCode::Up => 0x52,
        _ => return None,
    };
    Some(keys::report(mods, &[usage]))
}

fn is_quit(k: &KeyEvent) -> bool {
    // Ctrl+] arrives as ']' or (on many Unix terminals) '5' with CONTROL
    k.modifiers.contains(KeyModifiers::CONTROL)
        && matches!(k.code, KeyCode::Char(']') | KeyCode::Char('5'))
}

pub fn run(dev: &Device) -> Result<()> {
    let st = dev.status()?;
    eprintln!(
        "live: typing goes to profile {} ({}). Ctrl+] quits.\r",
        st.active + 1,
        st.link
    );
    terminal::enable_raw_mode()?;
    let r = (|| -> Result<()> {
        loop {
            // surface device events (link changes) without blocking typing
            while let Some(e) = dev.next_event(Duration::ZERO)? {
                if !matches!(e, blekbd::proto::Event::Log { .. }) {
                    eprint!("  [{e}]\r\n");
                }
            }
            if !event::poll(Duration::from_millis(100))? {
                continue;
            }
            if let TEvent::Key(k) = event::read()? {
                if k.kind == KeyEventKind::Release {
                    continue;
                }
                if is_quit(&k) {
                    return Ok(());
                }
                match map(&k) {
                    Some(rep) => {
                        if let Err(e) = dev.keyboard(&rep).and_then(|_| dev.keyboard(&keys::RELEASED)) {
                            eprint!("  [{e}]\r\n");
                        }
                    }
                    None => eprint!("  [no mapping for {:?}]\r\n", k.code),
                }
            }
        }
    })();
    terminal::disable_raw_mode()?;
    eprintln!();
    r
}

//! HID usage tables, key-name and combo parsing, US-layout text to reports.

use anyhow::{Result, anyhow, bail};

pub const MOD_LCTRL: u8 = 0x01;
pub const MOD_LSHIFT: u8 = 0x02;
pub const MOD_LALT: u8 = 0x04;
pub const MOD_LGUI: u8 = 0x08;
pub const MOD_RCTRL: u8 = 0x10;
pub const MOD_RSHIFT: u8 = 0x20;
pub const MOD_RALT: u8 = 0x40;
pub const MOD_RGUI: u8 = 0x80;

/// Builds an 8-byte boot keyboard report.
pub fn report(mods: u8, keys: &[u8]) -> [u8; 8] {
    let mut r = [0u8; 8];
    r[0] = mods;
    for (i, k) in keys.iter().take(6).enumerate() {
        r[2 + i] = *k;
    }
    r
}

pub const RELEASED: [u8; 8] = [0; 8];

fn modifier(name: &str) -> Option<u8> {
    Some(match name {
        "ctrl" | "control" | "lctrl" => MOD_LCTRL,
        "shift" | "lshift" => MOD_LSHIFT,
        "alt" | "lalt" | "option" | "opt" => MOD_LALT,
        "gui" | "win" | "cmd" | "meta" | "super" | "lgui" | "lwin" => MOD_LGUI,
        "rctrl" => MOD_RCTRL,
        "rshift" => MOD_RSHIFT,
        "ralt" | "altgr" => MOD_RALT,
        "rgui" | "rwin" => MOD_RGUI,
        _ => return None,
    })
}

/// Keyboard/Keypad page usage for a key name (lower-case).
pub fn key_usage(name: &str) -> Option<u8> {
    let b = name.as_bytes();
    if b.len() == 1 {
        let c = b[0];
        if c.is_ascii_lowercase() {
            return Some(0x04 + (c - b'a'));
        }
        if (b'1'..=b'9').contains(&c) {
            return Some(0x1E + (c - b'1'));
        }
        if c == b'0' {
            return Some(0x27);
        }
        // punctuation keys by their unshifted symbol
        return match c {
            b'-' => Some(0x2D),
            b'=' => Some(0x2E),
            b'[' => Some(0x2F),
            b']' => Some(0x30),
            b'\\' => Some(0x31),
            b';' => Some(0x33),
            b'\'' => Some(0x34),
            b'`' => Some(0x35),
            b',' => Some(0x36),
            b'.' => Some(0x37),
            b'/' => Some(0x38),
            _ => None,
        };
    }
    if let Some(n) = name.strip_prefix('f').and_then(|s| s.parse::<u8>().ok()) {
        return match n {
            1..=12 => Some(0x3A + n - 1),
            13..=24 => Some(0x68 + n - 13),
            _ => None,
        };
    }
    if let Some(n) = name.strip_prefix("kp").and_then(|s| s.parse::<u8>().ok()) {
        return match n {
            1..=9 => Some(0x59 + n - 1),
            0 => Some(0x62),
            _ => None,
        };
    }
    if let Some(hex) = name.strip_prefix("0x") {
        return u8::from_str_radix(hex, 16).ok();
    }
    Some(match name {
        "enter" | "return" | "ret" => 0x28,
        "esc" | "escape" => 0x29,
        "backspace" | "bksp" | "bs" => 0x2A,
        "tab" => 0x2B,
        "space" | "spc" => 0x2C,
        "minus" => 0x2D,
        "equal" | "equals" => 0x2E,
        "lbracket" | "leftbracket" => 0x2F,
        "rbracket" | "rightbracket" => 0x30,
        "backslash" => 0x31,
        "semicolon" => 0x33,
        "quote" | "apostrophe" => 0x34,
        "grave" | "backtick" => 0x35,
        "comma" => 0x36,
        "period" | "dot" => 0x37,
        "slash" => 0x38,
        "capslock" | "caps" => 0x39,
        "printscreen" | "prtsc" | "print" => 0x46,
        "scrolllock" => 0x47,
        "pause" | "break" => 0x48,
        "insert" | "ins" => 0x49,
        "home" => 0x4A,
        "pageup" | "pgup" => 0x4B,
        "delete" | "del" => 0x4C,
        "end" => 0x4D,
        "pagedown" | "pgdn" => 0x4E,
        "right" => 0x4F,
        "left" => 0x50,
        "down" => 0x51,
        "up" => 0x52,
        "numlock" => 0x53,
        "kpslash" | "kpdivide" => 0x54,
        "kpasterisk" | "kpmultiply" => 0x55,
        "kpminus" => 0x56,
        "kpplus" => 0x57,
        "kpenter" => 0x58,
        "kpdot" | "kpperiod" => 0x63,
        "menu" | "application" | "app" | "compose" => 0x65,
        "power" => 0x66,
        "mute" => 0x7F,
        "volumeup" => 0x80,
        "volumedown" => 0x81,
        _ => return None,
    })
}

/// A key chord: modifiers + up to 6 keys, e.g. "ctrl+alt+delete", "shift+a", "f5".
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Chord {
    pub mods: u8,
    pub keys: [u8; 6],
    pub nkeys: usize,
}

impl Chord {
    pub fn report(&self) -> [u8; 8] {
        report(self.mods, &self.keys[..self.nkeys])
    }
}

pub fn parse_chord(s: &str) -> Result<Chord> {
    let mut c = Chord { mods: 0, keys: [0; 6], nkeys: 0 };
    let lower = s.to_ascii_lowercase();
    // "+" alone or a trailing "++" means the plus key (shift+=)
    let parts: Vec<&str> = if lower == "+" {
        vec!["shift", "="]
    } else {
        lower.split('+').collect()
    };
    for part in parts {
        let part = part.trim();
        if part.is_empty() {
            bail!("empty key name in '{s}'");
        }
        if let Some(m) = modifier(part) {
            c.mods |= m;
        } else if let Some(u) = key_usage(part) {
            if c.nkeys == 6 {
                bail!("more than 6 keys in '{s}'");
            }
            c.keys[c.nkeys] = u;
            c.nkeys += 1;
        } else {
            bail!("unknown key '{part}' (try names like a, 1, enter, f5, left, ctrl, shift, 0x2c)");
        }
    }
    Ok(c)
}

/// US-layout mapping of a character to (usage, needs shift).
pub fn char_to_key(ch: char) -> Option<(u8, bool)> {
    let c = ch as u32;
    if c > 0x7F {
        return None;
    }
    let c = c as u8;
    Some(match c {
        b'a'..=b'z' => (0x04 + c - b'a', false),
        b'A'..=b'Z' => (0x04 + c - b'A', true),
        b'1'..=b'9' => (0x1E + c - b'1', false),
        b'0' => (0x27, false),
        b'\n' => (0x28, false),
        b'\t' => (0x2B, false),
        b' ' => (0x2C, false),
        b'!' => (0x1E, true),
        b'@' => (0x1F, true),
        b'#' => (0x20, true),
        b'$' => (0x21, true),
        b'%' => (0x22, true),
        b'^' => (0x23, true),
        b'&' => (0x24, true),
        b'*' => (0x25, true),
        b'(' => (0x26, true),
        b')' => (0x27, true),
        b'-' => (0x2D, false),
        b'_' => (0x2D, true),
        b'=' => (0x2E, false),
        b'+' => (0x2E, true),
        b'[' => (0x2F, false),
        b'{' => (0x2F, true),
        b']' => (0x30, false),
        b'}' => (0x30, true),
        b'\\' => (0x31, false),
        b'|' => (0x31, true),
        b';' => (0x33, false),
        b':' => (0x33, true),
        b'\'' => (0x34, false),
        b'"' => (0x34, true),
        b'`' => (0x35, false),
        b'~' => (0x35, true),
        b',' => (0x36, false),
        b'<' => (0x36, true),
        b'.' => (0x37, false),
        b'>' => (0x37, true),
        b'/' => (0x38, false),
        b'?' => (0x38, true),
        _ => return None,
    })
}

/// Converts text into a press/release report sequence (US layout).
/// A key repeated back-to-back is naturally separated by the release report.
pub fn text_to_reports(text: &str) -> Result<Vec<[u8; 8]>> {
    let mut out = Vec::with_capacity(text.len() * 2);
    for ch in text.chars() {
        let (u, shift) = char_to_key(ch).ok_or_else(|| {
            anyhow!("character {ch:?} has no key on the US layout (only ASCII is supported)")
        })?;
        out.push(report(if shift { MOD_LSHIFT } else { 0 }, &[u]));
        out.push(RELEASED);
    }
    Ok(out)
}

/// Consumer-control usage by name, or a hex/decimal number.
pub fn consumer_usage(name: &str) -> Result<u16> {
    let n = name.to_ascii_lowercase();
    if let Some(h) = n.strip_prefix("0x") {
        return u16::from_str_radix(h, 16).map_err(|e| anyhow!("bad usage '{name}': {e}"));
    }
    if let Ok(v) = n.parse::<u16>() {
        return Ok(v);
    }
    Ok(match n.as_str() {
        "playpause" | "play-pause" => 0xCD,
        "play" => 0xB0,
        "pause" => 0xB1,
        "next" | "nexttrack" => 0xB5,
        "prev" | "previous" | "prevtrack" => 0xB6,
        "stop" => 0xB7,
        "eject" => 0xB8,
        "mute" => 0xE2,
        "volup" | "volumeup" | "vol+" => 0xE9,
        "voldown" | "volumedown" | "vol-" => 0xEA,
        "brightnessup" | "bright+" => 0x6F,
        "brightnessdown" | "bright-" => 0x70,
        "mail" => 0x18A,
        "calculator" | "calc" => 0x192,
        "browser" => 0x196,
        "search" => 0x221,
        "home" => 0x223,
        "back" => 0x224,
        "forward" => 0x225,
        "refresh" => 0x227,
        _ => bail!("unknown media key '{name}' (e.g. playpause, next, prev, mute, volup, voldown)"),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chords() {
        let c = parse_chord("Ctrl+Alt+Delete").unwrap();
        assert_eq!(c.report(), [0x05, 0, 0x4C, 0, 0, 0, 0, 0]);
        assert_eq!(parse_chord("f5").unwrap().keys[0], 0x3E);
        assert_eq!(parse_chord("f13").unwrap().keys[0], 0x68);
        assert_eq!(parse_chord("win+l").unwrap().report(), [0x08, 0, 0x0F, 0, 0, 0, 0, 0]);
        assert_eq!(parse_chord("0x2c").unwrap().keys[0], 0x2C);
        assert_eq!(parse_chord("shift").unwrap().report(), [0x02, 0, 0, 0, 0, 0, 0, 0]);
        assert_eq!(parse_chord("+").unwrap().report(), [0x02, 0, 0x2E, 0, 0, 0, 0, 0]);
        assert!(parse_chord("ctrl+nosuchkey").is_err());
        assert!(parse_chord("ctrl++").is_err());
        assert!(parse_chord("a+b+c+d+e+f+g").is_err());
    }

    #[test]
    fn text() {
        let r = text_to_reports("Hi!\n").unwrap();
        assert_eq!(r.len(), 8);
        assert_eq!(r[0], [MOD_LSHIFT, 0, 0x0B, 0, 0, 0, 0, 0]);
        assert_eq!(r[1], RELEASED);
        assert_eq!(r[2], [0, 0, 0x0C, 0, 0, 0, 0, 0]);
        assert_eq!(r[4], [MOD_LSHIFT, 0, 0x1E, 0, 0, 0, 0, 0]);
        assert_eq!(r[6], [0, 0, 0x28, 0, 0, 0, 0, 0]);
        assert!(text_to_reports("é").is_err());
        // every printable ASCII char maps
        for c in 0x20u8..0x7F {
            assert!(char_to_key(c as char).is_some(), "{}", c as char);
        }
    }

    #[test]
    fn consumer() {
        assert_eq!(consumer_usage("volup").unwrap(), 0xE9);
        assert_eq!(consumer_usage("0x00cd").unwrap(), 0xCD);
        assert_eq!(consumer_usage("226").unwrap(), 226);
        assert!(consumer_usage("bogus").is_err());
    }
}

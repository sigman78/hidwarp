//! Windows keyboard events (set-1 scan code + extended flag, as a `WH_KEYBOARD_LL` hook sees
//! them) to HID usages. Mapping the *physical* key keeps the host's own layout in charge.

/// What a physical key becomes on the host.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Key {
    /// Keyboard/Keypad page (0x07) usage, including modifiers 0xE0..=0xE7.
    Kbd(u8),
    /// Consumer page (0x0C) usage: media and browser keys.
    Consumer(u16),
    /// A synthetic event Windows adds around real keys (the fake Shift around extended
    /// navigation keys, the fake LCtrl before AltGr). Passed through locally, never forwarded.
    Artifact,
    /// No mapping: blocked while forwarding, passed through locally.
    Unknown,
}

const VK_PAUSE: u32 = 0x13;
const VK_NUMLOCK: u32 = 0x90;

/// Maps one hook event. `scan` is `KBDLLHOOKSTRUCT.scanCode`, `extended` is `LLKHF_EXTENDED`,
/// `vk` is `vkCode` (needed only where the scan code is ambiguous).
pub fn map(scan: u32, extended: bool, vk: u32) -> Key {
    // AltGr: Windows sends a fake LCtrl whose scan code has bit 9 set (0x21D).
    if scan & 0x200 != 0 {
        return Key::Artifact;
    }
    let scan = (scan & 0xFF) as u8;
    // Pause and NumLock share scan code 0x45; the extended flag is unreliable between them.
    if scan == 0x45 {
        return match vk {
            VK_PAUSE => Key::Kbd(0x48),
            VK_NUMLOCK => Key::Kbd(0x53),
            _ if extended => Key::Kbd(0x53),
            _ => Key::Kbd(0x48),
        };
    }
    if extended { map_e0(scan) } else { map_plain(scan) }
}

fn map_plain(s: u8) -> Key {
    let u: u8 = match s {
        0x01 => 0x29,                     // Esc
        0x02..=0x0A => 0x1E + (s - 0x02), // 1..9
        0x0B => 0x27,                     // 0
        0x0C => 0x2D,                     // -
        0x0D => 0x2E,                     // =
        0x0E => 0x2A,                     // Backspace
        0x0F => 0x2B,                     // Tab
        0x10 => 0x14,                     // Q
        0x11 => 0x1A,                     // W
        0x12 => 0x08,                     // E
        0x13 => 0x15,                     // R
        0x14 => 0x17,                     // T
        0x15 => 0x1C,                     // Y
        0x16 => 0x18,                     // U
        0x17 => 0x0C,                     // I
        0x18 => 0x12,                     // O
        0x19 => 0x13,                     // P
        0x1A => 0x2F,                     // [
        0x1B => 0x30,                     // ]
        0x1C => 0x28,                     // Enter
        0x1D => 0xE0,                     // LCtrl
        0x1E => 0x04,                     // A
        0x1F => 0x16,                     // S
        0x20 => 0x07,                     // D
        0x21 => 0x09,                     // F
        0x22 => 0x0A,                     // G
        0x23 => 0x0B,                     // H
        0x24 => 0x0D,                     // J
        0x25 => 0x0E,                     // K
        0x26 => 0x0F,                     // L
        0x27 => 0x33,                     // ;
        0x28 => 0x34,                     // '
        0x29 => 0x35,                     // `
        0x2A => 0xE1,                     // LShift
        0x2B => 0x31,                     // \ (also ISO #~, which Windows folds into the same code)
        0x2C => 0x1D,                     // Z
        0x2D => 0x1B,                     // X
        0x2E => 0x06,                     // C
        0x2F => 0x19,                     // V
        0x30 => 0x05,                     // B
        0x31 => 0x11,                     // N
        0x32 => 0x10,                     // M
        0x33 => 0x36,                     // ,
        0x34 => 0x37,                     // .
        0x35 => 0x38,                     // /
        0x36 => 0xE5,                     // RShift
        0x37 => 0x55,                     // Keypad *
        0x38 => 0xE2,                     // LAlt
        0x39 => 0x2C,                     // Space
        0x3A => 0x39,                     // CapsLock
        0x3B..=0x44 => 0x3A + (s - 0x3B), // F1..F10
        0x46 => 0x47,                     // ScrollLock
        0x47 => 0x5F,                     // Keypad 7
        0x48 => 0x60,                     // Keypad 8
        0x49 => 0x61,                     // Keypad 9
        0x4A => 0x56,                     // Keypad -
        0x4B => 0x5C,                     // Keypad 4
        0x4C => 0x5D,                     // Keypad 5
        0x4D => 0x5E,                     // Keypad 6
        0x4E => 0x57,                     // Keypad +
        0x4F => 0x59,                     // Keypad 1
        0x50 => 0x5A,                     // Keypad 2
        0x51 => 0x5B,                     // Keypad 3
        0x52 => 0x62,                     // Keypad 0
        0x53 => 0x63,                     // Keypad .
        0x54 => 0x46,                     // SysRq (Alt+PrintScreen)
        0x56 => 0x64,                     // ISO \| (102nd key)
        0x57 => 0x44,                     // F11
        0x58 => 0x45,                     // F12
        0x59 => 0x67,                     // Keypad =
        0x64..=0x6E => 0x68 + (s - 0x64), // F13..F23
        0x70 => 0x88,                     // Katakana/Hiragana (International2)
        0x73 => 0x87,                     // Ro (International1)
        0x76 => 0x73,                     // F24
        0x79 => 0x8A,                     // Henkan (International4)
        0x7B => 0x8B,                     // Muhenkan (International5)
        0x7D => 0x89,                     // Yen (International3)
        0x7E => 0x85,                     // Keypad , (Brazil)
        _ => return Key::Unknown,
    };
    Key::Kbd(u)
}

fn map_e0(s: u8) -> Key {
    let u: u8 = match s {
        // fake shifts that Windows wraps around extended keys (NumLock on, or Shift held)
        0x2A | 0x36 => return Key::Artifact,
        0x1C => 0x58, // Keypad Enter
        0x1D => 0xE4, // RCtrl
        0x35 => 0x54, // Keypad /
        0x37 => 0x46, // PrintScreen
        0x38 => 0xE6, // RAlt / AltGr
        0x46 => 0x48, // Ctrl+Break -> Pause (Ctrl is already held)
        0x47 => 0x4A, // Home
        0x48 => 0x52, // Up
        0x49 => 0x4B, // PageUp
        0x4B => 0x50, // Left
        0x4D => 0x4F, // Right
        0x4F => 0x4D, // End
        0x50 => 0x51, // Down
        0x51 => 0x4E, // PageDown
        0x52 => 0x49, // Insert
        0x53 => 0x4C, // Delete
        0x5B => 0xE3, // LWin
        0x5C => 0xE7, // RWin
        0x5D => 0x65, // Menu (Application)
        _ => return map_e0_consumer(s),
    };
    Key::Kbd(u)
}

fn map_e0_consumer(s: u8) -> Key {
    let u: u16 = match s {
        0x10 => 0x0B6, // previous track
        0x19 => 0x0B5, // next track
        0x20 => 0x0E2, // mute
        0x21 => 0x192, // calculator
        0x22 => 0x0CD, // play/pause
        0x24 => 0x0B7, // stop
        0x2E => 0x0EA, // volume down
        0x30 => 0x0E9, // volume up
        0x32 => 0x223, // browser home
        0x65 => 0x221, // browser search
        0x66 => 0x22A, // browser favourites
        0x67 => 0x227, // browser refresh
        0x68 => 0x226, // browser stop
        0x69 => 0x225, // browser forward
        0x6A => 0x224, // browser back
        0x6B => 0x194, // my computer (local browser)
        0x6C => 0x18A, // mail
        0x6D => 0x183, // media select
        // Power (0x5E), Sleep (0x5F), Wake (0x63) need the Generic Desktop page: not supported
        _ => return Key::Unknown,
    };
    Key::Consumer(u)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn letters_digits_follow_position() {
        assert_eq!(map(0x10, false, 0), Key::Kbd(0x14)); // Q
        assert_eq!(map(0x1E, false, 0), Key::Kbd(0x04)); // A
        assert_eq!(map(0x2C, false, 0), Key::Kbd(0x1D)); // Z
        assert_eq!(map(0x32, false, 0), Key::Kbd(0x10)); // M
        assert_eq!(map(0x02, false, 0), Key::Kbd(0x1E)); // 1
        assert_eq!(map(0x0A, false, 0), Key::Kbd(0x26)); // 9
        assert_eq!(map(0x0B, false, 0), Key::Kbd(0x27)); // 0
    }

    #[test]
    fn every_letter_maps_to_a_distinct_usage() {
        let scans = [
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23,
            0x24, 0x25, 0x26, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32,
        ];
        let mut seen: Vec<u8> = scans
            .iter()
            .map(|&s| match map(s, false, 0) {
                Key::Kbd(u) => u,
                k => panic!("{s:#x} -> {k:?}"),
            })
            .collect();
        seen.sort();
        assert_eq!(seen, (0x04..=0x1D).collect::<Vec<u8>>());
    }

    #[test]
    fn function_keys() {
        assert_eq!(map(0x3B, false, 0), Key::Kbd(0x3A)); // F1
        assert_eq!(map(0x44, false, 0), Key::Kbd(0x43)); // F10
        assert_eq!(map(0x57, false, 0), Key::Kbd(0x44)); // F11
        assert_eq!(map(0x58, false, 0), Key::Kbd(0x45)); // F12
        assert_eq!(map(0x64, false, 0), Key::Kbd(0x68)); // F13
        assert_eq!(map(0x6E, false, 0), Key::Kbd(0x72)); // F23
        assert_eq!(map(0x76, false, 0), Key::Kbd(0x73)); // F24
    }

    #[test]
    fn modifiers_left_and_right() {
        assert_eq!(map(0x1D, false, 0xA2), Key::Kbd(0xE0));
        assert_eq!(map(0x2A, false, 0xA0), Key::Kbd(0xE1));
        assert_eq!(map(0x38, false, 0xA4), Key::Kbd(0xE2));
        assert_eq!(map(0x5B, true, 0x5B), Key::Kbd(0xE3));
        assert_eq!(map(0x1D, true, 0xA3), Key::Kbd(0xE4));
        assert_eq!(map(0x36, false, 0xA1), Key::Kbd(0xE5));
        assert_eq!(map(0x38, true, 0xA5), Key::Kbd(0xE6));
        assert_eq!(map(0x5C, true, 0x5C), Key::Kbd(0xE7));
    }

    #[test]
    fn extended_navigation_differs_from_keypad() {
        assert_eq!(map(0x47, true, 0), Key::Kbd(0x4A)); // Home
        assert_eq!(map(0x47, false, 0), Key::Kbd(0x5F)); // Keypad 7
        assert_eq!(map(0x1C, true, 0), Key::Kbd(0x58)); // Keypad Enter
        assert_eq!(map(0x1C, false, 0), Key::Kbd(0x28)); // Enter
        assert_eq!(map(0x35, true, 0), Key::Kbd(0x54)); // Keypad /
        assert_eq!(map(0x53, true, 0), Key::Kbd(0x4C)); // Delete
    }

    #[test]
    fn odd_keys() {
        assert_eq!(map(0x45, false, VK_PAUSE), Key::Kbd(0x48));
        assert_eq!(map(0x45, true, VK_NUMLOCK), Key::Kbd(0x53));
        assert_eq!(map(0x45, false, VK_NUMLOCK), Key::Kbd(0x53));
        assert_eq!(map(0x37, true, 0x2C), Key::Kbd(0x46)); // PrintScreen
        assert_eq!(map(0x54, false, 0x2C), Key::Kbd(0x46)); // Alt+PrintScreen
        assert_eq!(map(0x46, true, 0x03), Key::Kbd(0x48)); // Ctrl+Break
        assert_eq!(map(0x56, false, 0xE2), Key::Kbd(0x64)); // ISO extra key
    }

    #[test]
    fn artifacts() {
        assert_eq!(map(0x21D, false, 0xA2), Key::Artifact); // AltGr's fake LCtrl
        assert_eq!(map(0x2A, true, 0xA0), Key::Artifact); // fake LShift
        assert_eq!(map(0x36, true, 0xA1), Key::Artifact); // fake RShift
    }

    #[test]
    fn media_keys_are_consumer_usages() {
        assert_eq!(map(0x30, true, 0xAF), Key::Consumer(0xE9)); // volume up
        assert_eq!(map(0x2E, true, 0xAE), Key::Consumer(0xEA));
        assert_eq!(map(0x20, true, 0xAD), Key::Consumer(0xE2));
        assert_eq!(map(0x22, true, 0xB3), Key::Consumer(0xCD));
        assert_eq!(map(0x5E, true, 0), Key::Unknown); // power: not forwarded
    }
}

#include "scancode.h"

#include <format>

static Key map_plain(uint8_t s) {
    if (s >= 0x02 && s <= 0x0A) return Key::kbd(0x1E + (s - 0x02));  // 1..9
    if (s >= 0x3B && s <= 0x44) return Key::kbd(0x3A + (s - 0x3B));  // F1..F10
    if (s >= 0x64 && s <= 0x6E) return Key::kbd(0x68 + (s - 0x64));  // F13..F23
    uint8_t u;
    switch (s) {
        case 0x01: u = 0x29; break;  // Esc
        case 0x0B: u = 0x27; break;  // 0
        case 0x0C: u = 0x2D; break;  // -
        case 0x0D: u = 0x2E; break;  // =
        case 0x0E: u = 0x2A; break;  // Backspace
        case 0x0F: u = 0x2B; break;  // Tab
        case 0x10: u = 0x14; break;  // Q
        case 0x11: u = 0x1A; break;  // W
        case 0x12: u = 0x08; break;  // E
        case 0x13: u = 0x15; break;  // R
        case 0x14: u = 0x17; break;  // T
        case 0x15: u = 0x1C; break;  // Y
        case 0x16: u = 0x18; break;  // U
        case 0x17: u = 0x0C; break;  // I
        case 0x18: u = 0x12; break;  // O
        case 0x19: u = 0x13; break;  // P
        case 0x1A: u = 0x2F; break;  // [
        case 0x1B: u = 0x30; break;  // ]
        case 0x1C: u = 0x28; break;  // Enter
        case 0x1D: u = 0xE0; break;  // LCtrl
        case 0x1E: u = 0x04; break;  // A
        case 0x1F: u = 0x16; break;  // S
        case 0x20: u = 0x07; break;  // D
        case 0x21: u = 0x09; break;  // F
        case 0x22: u = 0x0A; break;  // G
        case 0x23: u = 0x0B; break;  // H
        case 0x24: u = 0x0D; break;  // J
        case 0x25: u = 0x0E; break;  // K
        case 0x26: u = 0x0F; break;  // L
        case 0x27: u = 0x33; break;  // ;
        case 0x28: u = 0x34; break;  // '
        case 0x29: u = 0x35; break;  // `
        case 0x2A: u = 0xE1; break;  // LShift
        case 0x2B: u = 0x31; break;  // \ (also ISO #~, which Windows folds into the same code)
        case 0x2C: u = 0x1D; break;  // Z
        case 0x2D: u = 0x1B; break;  // X
        case 0x2E: u = 0x06; break;  // C
        case 0x2F: u = 0x19; break;  // V
        case 0x30: u = 0x05; break;  // B
        case 0x31: u = 0x11; break;  // N
        case 0x32: u = 0x10; break;  // M
        case 0x33: u = 0x36; break;  // ,
        case 0x34: u = 0x37; break;  // .
        case 0x35: u = 0x38; break;  // /
        case 0x36: u = 0xE5; break;  // RShift
        case 0x37: u = 0x55; break;  // Keypad *
        case 0x38: u = 0xE2; break;  // LAlt
        case 0x39: u = 0x2C; break;  // Space
        case 0x3A: u = 0x39; break;  // CapsLock
        case 0x46: u = 0x47; break;  // ScrollLock
        case 0x47: u = 0x5F; break;  // Keypad 7
        case 0x48: u = 0x60; break;  // Keypad 8
        case 0x49: u = 0x61; break;  // Keypad 9
        case 0x4A: u = 0x56; break;  // Keypad -
        case 0x4B: u = 0x5C; break;  // Keypad 4
        case 0x4C: u = 0x5D; break;  // Keypad 5
        case 0x4D: u = 0x5E; break;  // Keypad 6
        case 0x4E: u = 0x57; break;  // Keypad +
        case 0x4F: u = 0x59; break;  // Keypad 1
        case 0x50: u = 0x5A; break;  // Keypad 2
        case 0x51: u = 0x5B; break;  // Keypad 3
        case 0x52: u = 0x62; break;  // Keypad 0
        case 0x53: u = 0x63; break;  // Keypad .
        case 0x54: u = 0x46; break;  // SysRq (Alt+PrintScreen)
        case 0x56: u = 0x64; break;  // ISO \| (102nd key)
        case 0x57: u = 0x44; break;  // F11
        case 0x58: u = 0x45; break;  // F12
        case 0x59: u = 0x67; break;  // Keypad =
        case 0x70: u = 0x88; break;  // Katakana/Hiragana (International2)
        case 0x73: u = 0x87; break;  // Ro (International1)
        case 0x76: u = 0x73; break;  // F24
        case 0x79: u = 0x8A; break;  // Henkan (International4)
        case 0x7B: u = 0x8B; break;  // Muhenkan (International5)
        case 0x7D: u = 0x89; break;  // Yen (International3)
        case 0x7E: u = 0x85; break;  // Keypad , (Brazil)
        default: return {};
    }
    return Key::kbd(u);
}

static Key map_e0_consumer(uint8_t s) {
    uint16_t u;
    switch (s) {
        case 0x10: u = 0x0B6; break;  // previous track
        case 0x19: u = 0x0B5; break;  // next track
        case 0x20: u = 0x0E2; break;  // mute
        case 0x21: u = 0x192; break;  // calculator
        case 0x22: u = 0x0CD; break;  // play/pause
        case 0x24: u = 0x0B7; break;  // stop
        case 0x2E: u = 0x0EA; break;  // volume down
        case 0x30: u = 0x0E9; break;  // volume up
        case 0x32: u = 0x223; break;  // browser home
        case 0x65: u = 0x221; break;  // browser search
        case 0x66: u = 0x22A; break;  // browser favourites
        case 0x67: u = 0x227; break;  // browser refresh
        case 0x68: u = 0x226; break;  // browser stop
        case 0x69: u = 0x225; break;  // browser forward
        case 0x6A: u = 0x224; break;  // browser back
        case 0x6B: u = 0x194; break;  // my computer (local browser)
        case 0x6C: u = 0x18A; break;  // mail
        case 0x6D:
            u = 0x183;
            break;  // media select
        // Power (0x5E), Sleep (0x5F), Wake (0x63) need the Generic Desktop page: not supported
        default: return {};
    }
    return Key::consumer(u);
}

static Key map_e0(uint8_t s) {
    uint8_t u;
    switch (s) {
        // fake shifts that Windows wraps around extended keys (NumLock on, or Shift held)
        case 0x2A:
        case 0x36: return {Key::Artifact};
        case 0x1C: u = 0x58; break;  // Keypad Enter
        case 0x1D: u = 0xE4; break;  // RCtrl
        case 0x35: u = 0x54; break;  // Keypad /
        case 0x37: u = 0x46; break;  // PrintScreen
        case 0x38: u = 0xE6; break;  // RAlt / AltGr
        case 0x46: u = 0x48; break;  // Ctrl+Break -> Pause (Ctrl is already held)
        case 0x47: u = 0x4A; break;  // Home
        case 0x48: u = 0x52; break;  // Up
        case 0x49: u = 0x4B; break;  // PageUp
        case 0x4B: u = 0x50; break;  // Left
        case 0x4D: u = 0x4F; break;  // Right
        case 0x4F: u = 0x4D; break;  // End
        case 0x50: u = 0x51; break;  // Down
        case 0x51: u = 0x4E; break;  // PageDown
        case 0x52: u = 0x49; break;  // Insert
        case 0x53: u = 0x4C; break;  // Delete
        case 0x5B: u = 0xE3; break;  // LWin
        case 0x5C: u = 0xE7; break;  // RWin
        case 0x5D: u = 0x65; break;  // Menu (Application)
        default: return map_e0_consumer(s);
    }
    return Key::kbd(u);
}

Key map_scancode(uint32_t scan, bool extended, uint32_t vk) {
    // AltGr: Windows sends a fake LCtrl whose scan code has bit 9 set (0x21D).
    if (scan & 0x200) return {Key::Artifact};
    auto s = uint8_t(scan & 0xFF);
    // Pause and NumLock share scan code 0x45; the extended flag is unreliable between them.
    if (s == 0x45) {
        if (vk == VK_PAUSE_) return Key::kbd(0x48);
        if (vk == VK_NUMLOCK_) return Key::kbd(0x53);
        return Key::kbd(extended ? 0x53 : 0x48);
    }
    return extended ? map_e0(s) : map_plain(s);
}

std::string to_string(Key k) {
    switch (k.kind) {
        case Key::Kbd: return std::format("Kbd({:#04x})", k.usage);
        case Key::Consumer: return std::format("Consumer({:#05x})", k.usage);
        case Key::Artifact: return "Artifact";
        default: return "Unknown";
    }
}

// Windows keyboard events (set-1 scan code + extended flag, as a WH_KEYBOARD_LL hook sees
// them) to HID usages. Mapping the *physical* key keeps the host's own layout in charge.
#pragma once
#include <cstdint>
#include <string>

// What a physical key becomes on the host.
struct Key {
    enum Kind : uint8_t {
        Kbd,       // Keyboard/Keypad page (0x07) usage, including modifiers 0xE0..0xE7
        Consumer,  // Consumer page (0x0C) usage: media and browser keys
        Artifact,  // synthetic event Windows adds around real keys: passed locally, never forwarded
        Unknown,   // no mapping: blocked while forwarding, passed through locally
    };
    Kind kind = Unknown;
    uint16_t usage = 0;

    static constexpr Key kbd(uint8_t u) { return {Kbd, u}; }
    static constexpr Key consumer(uint16_t u) { return {Consumer, u}; }
    bool operator==(const Key&) const = default;
};

constexpr uint32_t VK_PAUSE_ = 0x13;
constexpr uint32_t VK_NUMLOCK_ = 0x90;

// Maps one hook event. `scan` is KBDLLHOOKSTRUCT.scanCode, `extended` is LLKHF_EXTENDED,
// `vk` is vkCode (needed only where the scan code is ambiguous).
Key map_scancode(uint32_t scan, bool extended, uint32_t vk);

std::string to_string(Key k);

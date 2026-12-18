// Protocol messages on top of the firmware's framing (kbd/frame.h) and constants
// (kbd/proto.h): parsing of HELLO, STATUS and events, and their display text.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

extern "C" {
#include "kbd/frame.h"
}

using Bytes = std::vector<uint8_t>;

struct Frame {
    uint8_t type, seq;
    Bytes payload;
};

// One wire frame, delimiter included.
Bytes encode_frame(uint8_t type, uint8_t seq, std::span<const uint8_t> payload);

const char* status_name(uint8_t st);
const char* link_name(uint8_t link);
const char* log_level_name(uint8_t level);
const char* pairing_result_name(uint8_t r);
const char* error_name(uint8_t code);  // ERROR event codes (protocol 1.1)

// BLE address, LSB-first as on air.
struct Addr {
    uint8_t kind = 0;
    std::array<uint8_t, 6> val{};
    bool is_zero() const { return val == std::array<uint8_t, 6>{}; }
    std::string str(bool with_kind = true) const;
    bool operator==(const Addr&) const = default;
};

struct Profile {
    uint8_t index = 0;
    bool bonded = false, active = false;
    Addr own, peer;
    std::string label;
};

struct Hello {
    uint8_t major = 0, minor = 0, profiles = 0;
    std::string fw, name;
};

struct Status {
    uint8_t active = 0, link = 0;
    uint16_t pairing_left_s = 0;
    Addr peer;
    uint8_t proto_mode = 0, leds = 0;
    std::vector<Profile> profiles;
};

std::optional<Hello> parse_hello(std::span<const uint8_t> d);
std::optional<Status> parse_status(std::span<const uint8_t> d);

struct Event {
    enum Kind : uint8_t {
        Log,
        Boot,
        Link,
        ProfileChanged,
        PasskeyRequest,
        Pairing,
        Leds,
        Watchdog,
        NoWaitError,  // error response to a fire-and-forget (seq 0) request
        Error,        // device error raised or cleared (protocol 1.1)
        Unknown,
    };
    Kind kind = Unknown;
    uint8_t profile = 0;
    uint8_t level = 0;            // Log
    uint8_t link = 0;             // Link
    Addr peer;                    // Link
    uint8_t reason = 0;           // Link, Pairing; reset reason for Boot
    uint8_t result = 0;           // Pairing
    uint8_t leds = 0;             // Leds
    uint8_t req = 0, status = 0;  // NoWaitError
    uint8_t code = 0;             // Error
    bool active = false;          // Error
    std::string text;             // Log text, Boot firmware version
    Profile prof;                 // ProfileChanged
    Frame frame{};                // Unknown

    static Event parse(const Frame& f);
    std::string str() const;
};

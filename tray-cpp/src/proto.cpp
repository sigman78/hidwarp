#include "proto.h"

#include <format>

Bytes encode_frame(uint8_t type, uint8_t seq, std::span<const uint8_t> payload) {
    Bytes out(KBD_MAX_WIRE);
    out.resize(kbd_frame_encode(type, seq, payload.data(), payload.size(), out.data()));
    return out;
}

const char* status_name(uint8_t st) {
    static const char* n[] = {"OK",   "UNKNOWN_CMD", "BAD_LEN", "BAD_ARG", "NOT_READY",
                              "BUSY", "BAD_STATE",   "STORAGE", "INTERNAL"};
    return st < std::size(n) ? n[st] : "?";
}

const char* link_name(uint8_t link) {
    static const char* n[] = {"IDLE", "ADVERTISING", "PAIRING", "CONNECTED", "SECURED", "READY", "SWITCHING"};
    return link < std::size(n) ? n[link] : "?";
}

const char* log_level_name(uint8_t level) {
    static const char* n[] = {"-", "ERROR", "WARN", "INFO", "DEBUG"};
    return level < std::size(n) ? n[level] : "-";
}

const char* error_name(uint8_t code) {
    switch (code) {
        case KBD_ERR_BLE: return "BLE (advertising could not start, or the BLE stack reset)";
        case KBD_ERR_STORAGE: return "storage (saving settings or bonds failed)";
        default: return "unknown";
    }
}

const char* pairing_result_name(uint8_t r) {
    static const char* n[] = {"opened", "success", "failed", "timed out", "cancelled"};
    return r < std::size(n) ? n[r] : "?";
}

std::string Addr::str(bool with_kind) const {
    auto& v = val;
    auto s = std::format("{:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}", v[5], v[4], v[3], v[2], v[1], v[0]);
    return with_kind ? s + (kind == 1 ? " (random)" : " (public)") : s;
}

namespace {

// Cursor over a payload. Reading past the end sets `bad` and yields zeros.
struct Rd {
    std::span<const uint8_t> b;
    size_t i = 0;
    bool bad = false;

    uint8_t u8() {
        if (i >= b.size()) return bad = true, 0;
        return b[i++];
    }
    uint16_t u16() {
        uint16_t lo = u8();
        return uint16_t(lo | u8() << 8);
    }
    Addr addr(uint8_t kind) {
        Addr a{kind};
        for (auto& x : a.val) x = u8();
        return a;
    }
    std::string str(size_t n) {
        if (i + n > b.size()) return bad = true, std::string();
        std::string s(b.begin() + i, b.begin() + i + n);
        i += n;
        return s;
    }
    std::string str8() { return str(u8()); }
    std::string rest() { return str(b.size() - std::min(i, b.size())); }
    Profile profile() {
        Profile p;
        p.index = u8();
        uint8_t flags = u8();
        p.bonded = flags & KBD_PROFILE_F_BONDED, p.active = flags & KBD_PROFILE_F_ACTIVE;
        p.own = addr(1);
        p.peer = addr(u8());
        p.label = str8();
        return p;
    }
};

}  // namespace

std::optional<Hello> parse_hello(std::span<const uint8_t> d) {
    Rd r{d};
    Hello h{r.u8(), r.u8(), r.u8()};
    h.fw = r.str8();
    h.name = r.str8();
    return r.bad ? std::nullopt : std::optional(h);
}

std::optional<Status> parse_status(std::span<const uint8_t> d) {
    Rd r{d};
    Status s;
    s.active = r.u8();
    s.link = r.u8();
    s.pairing_left_s = r.u16();
    s.peer = r.addr(r.u8());
    s.proto_mode = r.u8();
    s.leds = r.u8();
    for (int n = r.u8(); n > 0 && !r.bad; n--) s.profiles.push_back(r.profile());
    return r.bad ? std::nullopt : std::optional(s);
}

Event Event::parse(const Frame& f) {
    Rd r{f.payload};
    Event e;
    switch (f.type) {
        case KBD_EVT_LOG: e = {Log}, e.level = r.u8(), e.text = r.rest(); break;
        case KBD_EVT_BOOT: e = {Boot}, e.reason = r.u8(), e.text = r.str8(); break;
        case KBD_EVT_LINK:
            e = {Link}, e.profile = r.u8(), e.link = r.u8(), e.peer = r.addr(r.u8()), e.reason = r.u8();
            break;
        case KBD_EVT_PROFILE: e = {ProfileChanged}, e.prof = r.profile(); break;
        case KBD_EVT_PASSKEY_REQUEST: e = {PasskeyRequest}, e.profile = r.u8(); break;
        case KBD_EVT_PAIRING: e = {Pairing}, e.profile = r.u8(), e.result = r.u8(), e.reason = r.u8(); break;
        case KBD_EVT_LEDS: e = {Leds}, e.profile = r.u8(), e.leds = r.u8(); break;
        case KBD_EVT_WATCHDOG: e = {Watchdog}; break;
        case KBD_EVT_ERROR: e = {Error}, e.code = r.u8(), e.active = r.u8(); break;
        default: r.bad = true;
    }
    if (r.bad) e = {Unknown}, e.frame = f;
    return e;
}

std::string Event::str() const {
    auto reason_text = reason ? std::format(" (reason 0x{:02x})", reason) : "";
    switch (kind) {
        case Log: return std::format("[{}] {}", log_level_name(level), text);
        case Boot: return std::format("device booted (fw {}, reset reason {})", text, reason);
        case Link:
            return std::format("profile {}: {}{}{}", profile + 1, link_name(link),
                               peer.is_zero() ? "" : " host " + peer.str(), reason_text);
        case ProfileChanged:
            return std::format("profile {} {}{}", prof.index + 1,
                               prof.bonded ? "bonded to " + prof.peer.str() : "empty",
                               prof.label.empty() ? "" : " \"" + prof.label + "\"");
        case PasskeyRequest:
            return std::format("profile {}: host asks for the passkey it displays", profile + 1);
        case Pairing:
            return std::format("profile {}: pairing {}{}", profile + 1, pairing_result_name(result),
                               reason_text);
        case Leds:
            return std::format("profile {}: host LEDs{}{}{}", profile + 1, leds & 1 ? " NUM" : "",
                               leds & 2 ? " CAPS" : "", leds & 4 ? " SCROLL" : "");
        case Watchdog: return "keepalive expired: device released all keys";
        case Error: return std::format("error{}: {}", active ? "" : " cleared", error_name(code));
        case NoWaitError:
            return std::format("request 0x{:02x} (no-wait) failed: {}", req, status_name(status));
        default: return std::format("unknown event 0x{:02x} ({} bytes)", frame.type, frame.payload.size());
    }
}

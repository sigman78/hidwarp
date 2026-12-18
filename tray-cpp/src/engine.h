// Key routing: decides, for every physical key event, whether it stays on Windows or goes to
// the BLE host, and keeps the host's key state.
//
// Rules:
// * A key goes to the side that is active when it goes **down**, and its key-up follows it
//   there. Modifiers never stick on either side when the mode changes mid-chord.
// * **Right Ctrl is the host key.** Tapped alone it toggles local <-> the last profile; held
//   with 1..3 it forwards to that profile, with 0 it returns to local. Hotkeys are never
//   forwarded. While forwarding, Right Ctrl is held back from the host until another key
//   shows it is a normal Ctrl chord. While local it reaches Windows at once (a lone RCtrl
//   tap is harmless there).
// * Leaving a forwarding target drops every key held on the host. Their key-ups are then
//   swallowed.
//
// No platform code here, so it is unit-tested on any OS.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "scancode.h"

struct Mode {
    int8_t profile = -1;  // -1 = local, else forwarding to profile index 0..

    static constexpr Mode local() { return {}; }
    static constexpr Mode forward(uint8_t p) { return {int8_t(p)}; }
    bool forwarding() const { return profile >= 0; }
    bool operator==(const Mode&) const = default;
};
std::string to_string(Mode m);

using Report = std::array<uint8_t, 8>;
Report make_report(uint8_t mods, std::initializer_list<uint8_t> keys);

struct Action {
    enum Kind : uint8_t {
        SendReport,    // send this boot-keyboard report to the host
        SendConsumer,  // send this consumer usage (0 = released)
        ModeChanged,   // keys held on the host were dropped; the receiver releases them on
                       // the device and selects the new profile
        ReleaseAll,    // keys held on the host were dropped without a mode change
    };
    Kind kind;
    Report report{};
    uint16_t usage = 0;
    Mode from, to;

    static Action rep(const Report& r) { return {SendReport, r}; }
    static Action consumer(uint16_t u) { return {SendConsumer, {}, u}; }
    static Action mode(Mode from, Mode to) { return {ModeChanged, {}, 0, from, to}; }
    bool operator==(const Action&) const = default;
};
using Actions = std::vector<Action>;

struct Verdict {
    bool block = false;  // swallow the event: Windows never sees it
    Actions actions;
    bool operator==(const Verdict&) const = default;
};

constexpr uint8_t HOST_KEY = 0xE4;  // Right Ctrl

class Engine {
public:
    Engine(uint8_t profiles, uint8_t last);

    Mode mode() const { return mode_; }
    uint8_t last_profile() const { return last_; }  // where a host-key tap forwards to
    bool forwarding() const { return mode_.forwarding(); }
    bool remote_held() const;  // any key or modifier held on the host
    Report report() const;     // the host's current key state

    Actions set_mode(Mode to);  // from outside: menu, device lost, session lock
    Actions toggle();
    // Drops every key held on the host (e.g. the secure desktop took the keyboard, so their
    // key-ups will never arrive). Stays in the current mode.
    Actions release_remote();
    // One physical (not injected) key event. `time_ms` is the event timestamp.
    Verdict key(Key key, bool down, uint32_t time_ms);

    uint32_t tap_ms = 400;  // a host-key press longer than this is not a tap

private:
    enum class Route : uint8_t {
        Local,
        Remote,
        Swallowed,  // down was swallowed (hotkey digit, or host released under it); swallow the up
        Deferred,   // the host key, held back from the host until it turns out to be a chord
    };

    void drop_remote();
    std::optional<Mode> hotkey_target(uint8_t u) const;
    void host_key(bool down, uint32_t t, Verdict& v);
    void flush_host_key(Verdict& v);
    void kbd_key(uint8_t u, bool down, Verdict& v);
    void consumer_key(uint16_t u, bool down, Verdict& v);

    Mode mode_;
    uint8_t last_, profiles_;
    std::array<std::optional<Route>, 256> kbd_{};
    std::vector<std::pair<uint16_t, Route>> consumer_;
    std::vector<uint8_t> remote_keys_;
    uint8_t remote_mods_ = 0;
    std::vector<uint16_t> remote_consumer_;
    struct {
        bool down = false, used = false;
        uint32_t t0 = 0;
    } host_;
};

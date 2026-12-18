// Device worker: owns the serial connection and is the only thread that does device I/O.
//
// It receives the key reports and mode changes from the hook thread (in order, through one
// channel) and the commands from the UI. It finds and reconnects to the device, follows the
// link state of the forwarding target, and asks for local mode whenever keys could otherwise
// be swallowed without reaching a host (device gone, host gone, profile not paired).
//
// Platform services (asking the hook for a mode change, notifying the UI, Caps Lock) go
// through the Host interface, so this module is tested against a fake device.
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "chan.h"
#include "device.h"
#include "engine.h"

constexpr ms READY_GRACE = 8s;  // how long a newly selected host may take to become READY

struct Msg {
    enum Kind : uint8_t {
        // from the hook thread, in key order
        Keys,
        Media,
        ModeChanged,
        ReleaseAll,
        // from the UI
        Pair,     // open the pairing window on `profile` for `timeout_s`; store `label`
        Passkey,  // the passkey the host shows, or nullopt to reject
        PairCancel,
        Unpair,  // forget `profile`
        Pause,   // `on`: release the port so other tools (the CLI) can use it; or take it back
        Quit,
    };
    Kind kind;
    Report report{};
    uint16_t usage = 0;
    Mode from, to;
    uint8_t profile = 0;
    uint16_t timeout_s = 0;
    std::string label;
    std::optional<uint32_t> passkey;
    bool on = false;

    static Msg keys(const Report& r) { return {Keys, r}; }
    static Msg media(uint16_t u) { return {Media, {}, u}; }
    static Msg mode(Mode from, Mode to) { return {ModeChanged, {}, 0, from, to}; }
    static Msg pair(uint8_t p, uint16_t secs, std::string label) {
        return {Pair, {}, 0, {}, {}, p, secs, label};
    }
    static Msg pass(std::optional<uint32_t> code) { return {Passkey, {}, 0, {}, {}, 0, 0, {}, code}; }
    static Msg unpair(uint8_t p) { return {Unpair, {}, 0, {}, {}, p}; }
    static Msg pause(bool on) { return {Pause, {}, 0, {}, {}, 0, 0, {}, {}, on}; }
};

struct Conn {
    enum State : uint8_t { Searching, Paused, Connected } state = Searching;
    std::string why;             // Searching: why it is not connected
    std::string port, fw, name;  // Connected
    bool operator==(const Conn&) const = default;
};

// What the UI shows.
struct Snapshot {
    Conn conn;
    Mode mode;
    std::optional<Status> status;
    bool target_ready = false;  // forwarding, and the target host is READY
};

struct PairEvent {
    enum Kind : uint8_t { Opened, HostConnected, PasskeyRequest, Done } kind;
    uint16_t secs = 0;  // Opened
    Addr host;          // HostConnected
    bool ok = false;    // Done
    std::string text;   // Done
    bool operator==(const PairEvent&) const = default;
};

struct UiEvent {
    enum Kind : uint8_t { State, Notify, Pair } kind;
    Snapshot snap;
    std::string title, text;
    bool warn = false;
    PairEvent pair{};
};

// Platform services the worker needs.
struct Host {
    virtual ~Host() = default;
    virtual void force_mode(Mode m) = 0;  // ask the hook thread; it answers with Msg::ModeChanged
    virtual void ui(UiEvent ev) = 0;
    virtual bool caps_lock() = 0;
    virtual void set_caps_lock(bool on) = 0;
};

struct Connection {
    std::unique_ptr<Device> dev;
    Hello hello;
    std::string port;
};
using Opener = std::function<Connection()>;  // throws when no device answers

class Worker {
public:
    Worker(Host& host, Chan<Msg>& rx, Opener open) : host_(host), rx_(rx), open_(std::move(open)) {}
    void run();

    ms ready_grace = READY_GRACE;

private:
    using Clock = std::chrono::steady_clock;
    enum class Target : uint8_t { None, Waiting, Ready };

    Snapshot snapshot() const { return {conn_, mode_, status_, target_ == Target::Ready}; }
    void notify(const std::string& title, const std::string& text, bool warn);
    void connect();
    void lost(const std::string& why);
    Bytes call(uint8_t type, std::span<const uint8_t> payload = {});
    bool try_call(uint8_t type, std::span<const uint8_t> payload = {});
    void send_nowait(uint8_t type, std::span<const uint8_t> payload);
    void refresh_status();
    void shutdown();
    void handle(Msg m);
    void buffer(Msg m);
    void replay_pending();
    void release_all();
    void mode_changed(Mode from, Mode to);
    void pair(uint8_t profile, uint16_t timeout_s, const std::string& label);
    void pair_done(bool ok, std::string text);
    void poll_device();
    void event(const Event& e);
    std::string profile_name(uint8_t p) const;
    void mirror_caps(uint8_t leds);
    void keepalive();
    void check_target();

    Host& host_;
    Chan<Msg>& rx_;
    Opener open_;
    std::unique_ptr<Device> dev_;
    Conn conn_{Conn::Searching, "starting"};
    std::optional<Status> status_;
    Mode mode_;
    Target target_ = Target::None;
    Clock::time_point deadline_, next_connect_ = Clock::now(), last_tx_ = Clock::now();
    int failures_ = 0;
    std::optional<ms> ping_every_ = 600ms;
    bool kbd_held_ = false, consumer_held_ = false;
    std::optional<bool> saved_caps_;
    std::optional<std::pair<uint8_t, std::string>> pair_label_;
    std::vector<Msg> pending_;  // key reports typed while the target connects; replayed on READY
    bool dirty_ = true;
};

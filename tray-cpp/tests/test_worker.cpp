// Worker tests against an in-process fake device that speaks the real framing.
#include <algorithm>
#include <ranges>

#include "../src/worker.h"
#include "test.h"

// ------------------------------------------------------------------ in-memory pipe

// The device -> host direction; host -> device writes go straight to the fake.
struct Pipe {
    Chan<Bytes> to_host;
    std::atomic<bool> closed{false};
};

class Fake;

struct FakeTransport : Transport {
    std::shared_ptr<Pipe> pipe;
    Fake* fake;
    kbd_deframer_t de;
    Bytes buf;

    FakeTransport(std::shared_ptr<Pipe> p, Fake* f) : pipe(std::move(p)), fake(f) { kbd_deframer_init(&de); }
    int read(uint8_t* out, size_t n) override {
        if (buf.empty()) {
            if (pipe->closed) return -1;
            auto b = pipe->to_host.recv(10ms);
            if (!b) return 0;
            buf = std::move(*b);
        }
        n = std::min(n, buf.size());
        std::copy_n(buf.begin(), n, out);
        buf.erase(buf.begin(), buf.begin() + n);
        return int(n);
    }
    bool write(std::span<const uint8_t> data) override;
};

// ------------------------------------------------------------------ fake device

class Fake {
public:
    struct Req {
        uint8_t type, seq;
        Bytes payload;
    };

    std::mutex mu;
    bool plugged = true;
    uint8_t active = 0, link_state = 0, leds = 0, ev_seq = 0;
    bool bonded[3] = {true, true, false};
    bool present[3] = {true, true, false};  // hosts that reconnect when their profile is selected
    uint16_t keepalive_ms = 300;
    std::vector<Req> rx;
    std::shared_ptr<Pipe> out;

    void emit(uint8_t type, Bytes payload) {
        std::lock_guard lk(mu);
        if (out) out->to_host.send(encode_frame(type, ev_seq++, payload));
    }

    void link(uint8_t profile, uint8_t link) {
        {
            std::lock_guard lk(mu);
            active = profile, link_state = link;
        }
        emit(KBD_EVT_LINK, {profile, link, 0, 1, 2, 3, 4, 5, 6, 0});
    }

    void unplug() {
        std::lock_guard lk(mu);
        plugged = false;
        if (out) out->closed = true;
        out.reset();
    }

    void set_present(int p, bool v) {
        std::lock_guard lk(mu);
        present[p] = v;
    }

    void set_plugged(bool v) {
        std::lock_guard lk(mu);
        plugged = v;
    }

    // Requests received of one type: (seq, payload).
    std::vector<std::pair<uint8_t, Bytes>> requests(uint8_t type) {
        std::lock_guard lk(mu);
        std::vector<std::pair<uint8_t, Bytes>> r;
        for (auto& q : rx)
            if (q.type == type) r.emplace_back(q.seq, q.payload);
        return r;
    }

    bool got(uint8_t type, const Bytes& payload) {
        return std::ranges::any_of(requests(type), [&](auto& r) { return r.second == payload; });
    }

    Bytes status_payload() {
        Bytes p{active, link_state, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, leds, 3};
        for (uint8_t i = 0; i < 3; i++) {
            auto flags = uint8_t(int(bonded[i]) | int(i == active) << 1);
            p.insert(p.end(), {i, flags, uint8_t(0xC0 + i), 0, 0, 0, 0, 0xC0, 0, 9, 9, 9, 9, 9, 9, 2, 'h',
                               uint8_t('1' + i)});
        }
        return p;
    }

    void handle(uint8_t type, uint8_t seq, Bytes pl) {
        std::optional<Bytes> resp;
        std::vector<std::pair<uint8_t, uint8_t>> events;
        std::shared_ptr<Pipe> o;
        {
            std::lock_guard lk(mu);
            rx.push_back({type, seq, pl});
            o = out;
            switch (type) {
                case KBD_REQ_HELLO:
                    resp =
                        Bytes{0, 1, 0, 3, 6, 'f', 'a', 'k', 'e', '-', '1', 6, 'b', 'l', 'e', 'k', 'b', 'd'};
                    break;
                case KBD_REQ_STATUS: {
                    resp = Bytes{0};
                    auto s = status_payload();
                    resp->insert(resp->end(), s.begin(), s.end());
                    break;
                }
                case KBD_REQ_CONFIG_GET:
                    resp = Bytes{0, pl[0], uint8_t(keepalive_ms), uint8_t(keepalive_ms >> 8)};
                    break;
                case KBD_REQ_SELECT:
                    events.emplace_back(pl[0], uint8_t(KBD_LINK_ADVERTISING));
                    if (present[pl[0]]) events.emplace_back(pl[0], uint8_t(KBD_LINK_READY));
                    [[fallthrough]];
                default:
                    if (seq) resp = Bytes{0};
            }
        }
        if (resp && o) o->to_host.send(encode_frame(type | 0x80, seq, *resp));
        for (auto [p, l] : events) link(p, l);
    }

    // An opener that connects to this fake, if plugged in.
    Opener opener() {
        return [this] {
            auto pipe = std::make_shared<Pipe>();
            {
                std::lock_guard lk(mu);
                if (!plugged) throw std::runtime_error("not plugged");
                out = pipe;
            }
            auto dev = std::make_unique<Device>(std::make_unique<FakeTransport>(pipe, this), 500ms);
            auto hello = dev->hello();
            return Connection{std::move(dev), hello, "FAKE"};
        };
    }
};

bool FakeTransport::write(std::span<const uint8_t> data) {
    if (pipe->closed) return false;
    struct Ctx {
        Fake* f;
    } ctx{fake};
    kbd_deframer_feed(
        &de, data.data(), data.size(),
        [](void* c, uint8_t type, uint8_t seq, const uint8_t* p, size_t len) {
            static_cast<Ctx*>(c)->f->handle(type, seq, Bytes(p, p + len));
        },
        &ctx);
    return true;
}

// ------------------------------------------------------------------ test host

// Plays the hook thread (mode authority) and the UI.
struct TestHost : Host {
    Chan<Msg>& to_worker;
    std::mutex mu;
    Mode mode;
    bool caps = false;
    std::vector<UiEvent> ui_events;

    explicit TestHost(Chan<Msg>& c) : to_worker(c) {}
    void force_mode(Mode m) override {
        std::lock_guard lk(mu);
        if (mode != m) to_worker.send(Msg::mode(std::exchange(mode, m), m));
    }
    void ui(UiEvent ev) override {
        std::lock_guard lk(mu);
        ui_events.push_back(std::move(ev));
    }
    bool caps_lock() override {
        std::lock_guard lk(mu);
        return caps;
    }
    void set_caps_lock(bool on) override {
        std::lock_guard lk(mu);
        caps = on;
    }
};

struct Rig {
    Fake fake;
    Chan<Msg> tx;
    TestHost host{tx};
    Worker worker;
    std::thread thread;

    explicit Rig(ms grace) : worker(host, tx, fake.opener()) {
        worker.ready_grace = grace;
        thread = std::thread([this] { worker.run(); });
        wait("connected", [&] { return conn() == Conn::Connected; });
    }
    ~Rig() {
        tx.send({Msg::Quit});
        thread.join();
    }

    // What the user does with a hotkey: the engine changes mode and tells the worker.
    void set_mode(Mode m) { host.force_mode(m); }
    void send(Msg m) { tx.send(std::move(m)); }

    Mode mode() {
        std::lock_guard lk(host.mu);
        return host.mode;
    }
    bool caps() { return host.caps_lock(); }

    std::optional<Snapshot> snapshot() {
        std::lock_guard lk(host.mu);
        for (auto& e : std::views::reverse(host.ui_events))
            if (e.kind == UiEvent::State) return e.snap;
        return std::nullopt;
    }
    Conn::State conn() {
        auto s = snapshot();
        return s ? s->conn.state : Conn::Searching;
    }
    bool ready() {
        auto s = snapshot();
        return s && s->target_ready;
    }
    bool noted(const std::string& title) {
        std::lock_guard lk(host.mu);
        return std::ranges::any_of(host.ui_events,
                                   [&](auto& e) { return e.kind == UiEvent::Notify && e.title == title; });
    }
    bool pair_event(auto pred) {
        std::lock_guard lk(host.mu);
        return std::ranges::any_of(host.ui_events,
                                   [&](auto& e) { return e.kind == UiEvent::Pair && pred(e.pair); });
    }

    static void wait(const char* what, auto cond) {
        auto t0 = std::chrono::steady_clock::now();
        while (!cond()) {
            if (std::chrono::steady_clock::now() - t0 > 5s)
                throw TestFailure{std::format("timed out waiting for {}", what)};
            std::this_thread::sleep_for(5ms);
        }
    }
};

static const Report KEY_A{0, 0, 4}, KEY_B{0, 0, 5}, NONE{};
static Bytes bytes(const Report& r) { return Bytes(r.begin(), r.end()); }

// ------------------------------------------------------------------ tests

TEST(forwarding_selects_profile_and_streams_reports_with_keepalive) {
    Rig r(5s);
    r.set_mode(Mode::forward(1));
    r.wait("SELECT 2", [&] { return r.fake.got(KBD_REQ_SELECT, {1}); });
    r.wait("target ready", [&] { return r.ready(); });

    Report rep{2, 0, 4};
    r.send(Msg::keys(rep));
    r.wait("report", [&] {
        return std::ranges::contains(r.fake.requests(KBD_REQ_KEYBOARD),
                                     std::pair<uint8_t, Bytes>(uint8_t(0), bytes(rep)));
    });
    // keepalive 300 ms -> a PING at least every 100 ms while a key is held
    r.wait("pings", [&] { return r.fake.requests(KBD_REQ_PING).size() >= 3; });
    r.send(Msg::keys(NONE));
    std::this_thread::sleep_for(50ms);
    auto n = r.fake.requests(KBD_REQ_PING).size();
    std::this_thread::sleep_for(300ms);
    CHECK_MSG(r.fake.requests(KBD_REQ_PING).size() == n, "no pings once released");
    CHECK_EQ(r.mode(), Mode::forward(1));
}

TEST(host_link_drop_goes_local_and_releases) {
    Rig r(5s);
    r.set_mode(Mode::forward(1));
    r.wait("ready", [&] { return r.ready(); });
    r.send(Msg::keys(KEY_A));
    r.fake.link(1, KBD_LINK_ADVERTISING);  // host went away
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.wait("release", [&] { return !r.fake.requests(KBD_REQ_RELEASE_ALL).empty(); });
    r.wait("notified", [&] { return r.noted("Host disconnected"); });
}

TEST(unpaired_profile_is_refused) {
    Rig r(5s);
    r.set_mode(Mode::forward(2));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    CHECK(r.fake.requests(KBD_REQ_SELECT).empty());
    r.wait("notified", [&] { return r.noted("Not forwarding"); });
}

TEST(absent_host_times_out_to_local) {
    Rig r(200ms);
    r.fake.set_present(1, false);
    r.set_mode(Mode::forward(1));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.wait("notified", [&] { return r.noted("Host not reachable"); });
}

TEST(unplug_goes_local_then_reconnects) {
    Rig r(5s);
    r.set_mode(Mode::forward(1));
    r.wait("ready", [&] { return r.ready(); });
    r.fake.unplug();
    r.send(Msg::keys(KEY_A));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.wait("notified", [&] { return r.noted("HIDWarp disconnected"); });
    r.wait("searching", [&] { return r.conn() == Conn::Searching; });
    r.fake.set_plugged(true);
    r.wait("reconnected", [&] { return r.conn() == Conn::Connected; });
}

TEST(forwarding_without_device_is_refused) {
    Rig r(5s);
    r.send(Msg::pause(true));
    r.wait("paused", [&] { return r.conn() == Conn::Paused; });
    r.set_mode(Mode::forward(0));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.send(Msg::pause(false));
    r.wait("reconnected", [&] { return r.conn() == Conn::Connected; });
}

TEST(caps_lock_mirrors_host_and_is_restored) {
    Rig r(5s);
    r.set_mode(Mode::forward(1));
    r.wait("ready", [&] { return r.ready(); });
    r.fake.emit(KBD_EVT_LEDS, {1, 2});
    r.wait("caps on", [&] { return r.caps(); });
    r.fake.emit(KBD_EVT_LEDS, {0, 2});  // another profile's LEDs are ignored
    r.fake.emit(KBD_EVT_LEDS, {1, 0});
    r.wait("caps off", [&] { return !r.caps(); });
    r.fake.emit(KBD_EVT_LEDS, {1, 2});
    r.wait("caps on", [&] { return r.caps(); });
    r.set_mode(Mode::local());
    r.wait("restored", [&] { return !r.caps(); });
}

TEST(pairing_flow_goes_local_sends_passkey_and_label) {
    Rig r(5s);
    r.set_mode(Mode::forward(0));  // already active: no SELECT, wait for its host
    std::this_thread::sleep_for(50ms);
    CHECK(r.fake.requests(KBD_REQ_SELECT).empty());
    r.fake.link(0, KBD_LINK_READY);
    r.wait("ready", [&] { return r.ready(); });
    r.send(Msg::pair(2, 60, "laptop"));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.wait("PAIR_START", [&] { return r.fake.got(KBD_REQ_PAIR_START, {2, 60, 0}); });
    r.fake.emit(KBD_EVT_PASSKEY_REQUEST, {2});
    r.wait("passkey ui",
           [&] { return r.pair_event([](auto& p) { return p.kind == PairEvent::PasskeyRequest; }); });
    r.send(Msg::pass(123456));
    r.wait("PASSKEY", [&] { return r.fake.got(KBD_REQ_PASSKEY, {1, 0x40, 0xE2, 0x01, 0x00}); });
    r.fake.emit(KBD_EVT_PAIRING, {2, KBD_PAIR_SUCCESS, 0});
    r.wait("label", [&] { return r.fake.got(KBD_REQ_SET_LABEL, {2, 6, 'l', 'a', 'p', 't', 'o', 'p'}); });
    r.wait("done", [&] { return r.pair_event([](auto& p) { return p.kind == PairEvent::Done && p.ok; }); });
}

TEST(keys_typed_while_connecting_are_replayed_in_order) {
    Rig r(5s);
    r.fake.set_present(1, false);  // the host takes a while
    r.set_mode(Mode::forward(1));
    r.wait("SELECT", [&] { return r.fake.got(KBD_REQ_SELECT, {1}); });
    for (auto& rep : {KEY_A, NONE, KEY_B, NONE}) r.send(Msg::keys(rep));
    std::this_thread::sleep_for(100ms);
    CHECK_MSG(r.fake.requests(KBD_REQ_KEYBOARD).empty(), "held back while connecting");
    r.fake.link(1, KBD_LINK_READY);
    r.wait("replayed", [&] { return r.fake.requests(KBD_REQ_KEYBOARD).size() == 4; });
    std::vector<Bytes> got;
    for (auto& [seq, p] : r.fake.requests(KBD_REQ_KEYBOARD)) {
        CHECK_MSG(seq != 0, "replay uses acknowledged requests");
        got.push_back(p);
    }
    CHECK(got == (std::vector<Bytes>{bytes(KEY_A), bytes(NONE), bytes(KEY_B), bytes(NONE)}));
    r.send(Msg::keys(KEY_A));  // later keys go straight out again
    r.wait("live", [&] {
        return std::ranges::any_of(r.fake.requests(KBD_REQ_KEYBOARD), [](auto& q) { return q.first == 0; });
    });
}

TEST(keys_typed_for_a_host_that_never_comes_are_dropped) {
    Rig r(200ms);
    r.fake.set_present(1, false);
    r.set_mode(Mode::forward(1));
    r.send(Msg::keys(KEY_A));
    r.wait("local", [&] { return r.mode() == Mode::local(); });
    r.fake.link(1, KBD_LINK_READY);  // too late
    std::this_thread::sleep_for(100ms);
    CHECK(r.fake.requests(KBD_REQ_KEYBOARD).empty());
}

TEST(device_error_is_notified) {
    Rig r(5s);
    r.fake.emit(KBD_EVT_ERROR, {KBD_ERR_BLE, 1});
    r.wait("notified", [&] { return r.noted("HIDWarp device error"); });
}

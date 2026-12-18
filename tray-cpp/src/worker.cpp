#include "worker.h"

#include "log.h"

static constexpr ms POLL = 20ms;
// Reports kept while the selected host connects (each is a full key state, so dropping the
// oldest on overflow never leaves a key stuck).
static constexpr size_t PENDING_MAX = 512;

void Worker::run() {
    for (;;) {
        if (!dev_ && conn_.state != Conn::Paused && Clock::now() >= next_connect_) connect();
        if (auto m = rx_.recv(POLL)) {
            if (m->kind == Msg::Quit) break;
            handle(std::move(*m));
        }
        poll_device();
        keepalive();
        check_target();
        if (dirty_) {
            dirty_ = false;
            host_.ui({UiEvent::State, snapshot()});
        }
    }
    shutdown();
}

void Worker::notify(const std::string& title, const std::string& text, bool warn) {
    logln("notify: {}: {}", title, text);
    host_.ui({UiEvent::Notify, {}, title, text, warn});
}

// ------------------------------------------------------------------ connection

void Worker::connect() {
    try {
        auto c = open_();
        logln("connected on {}: fw {} name \"{}\"", c.port, c.hello.fw, c.hello.name);
        failures_ = 0;
        conn_ = {Conn::Connected, "", c.port, c.hello.fw, c.hello.name};
        ping_every_ = 600ms;
        try {
            uint8_t key[] = {KBD_CFG_KEEPALIVE_MS};
            auto d = c.dev->call(KBD_REQ_CONFIG_GET, key);
            if (d.size() >= 3) {
                auto v = d[1] | d[2] << 8;
                ping_every_ = v ? std::optional(std::max(ms(v / 3), 50ms)) : std::nullopt;
            }
        } catch (const std::exception&) {
        }
        try {
            status_ = c.dev->status();
        } catch (const std::exception&) {
            status_.reset();
        }
        dev_ = std::move(c.dev);
        dirty_ = true;
    } catch (const std::exception& e) {
        if (conn_ != Conn{Conn::Searching, e.what()}) {
            logln("device not available: {}", e.what());
            conn_ = {Conn::Searching, e.what()};
            dirty_ = true;
        }
        failures_++;
        next_connect_ = Clock::now() + (failures_ < 5 ? 2s : 5s);
    }
}

void Worker::lost(const std::string& why) {
    logln("device lost: {}", why);
    dev_.reset();
    status_.reset();
    conn_ = {Conn::Searching, why};
    next_connect_ = Clock::now() + 500ms;
    kbd_held_ = consumer_held_ = false;
    pending_.clear();
    dirty_ = true;
    if (mode_.forwarding()) {
        host_.force_mode(Mode::local());
        notify("HIDWarp disconnected", "Keys go to Windows again.", true);
    }
}

// Runs a request; a transport failure (not a device error status) drops the device.
Bytes Worker::call(uint8_t type, std::span<const uint8_t> payload) {
    if (!dev_) throw std::runtime_error("HIDWarp device not connected");
    Response r;
    try {
        r = dev_->request(type, payload);
    } catch (const std::exception& e) {
        lost(e.what());
        throw;
    }
    last_tx_ = Clock::now();
    return r.ok();
}

bool Worker::try_call(uint8_t type, std::span<const uint8_t> payload) {
    try {
        call(type, payload);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void Worker::send_nowait(uint8_t type, std::span<const uint8_t> payload) {
    if (!dev_) return;
    try {
        dev_->send_nowait(type, payload);
        last_tx_ = Clock::now();
    } catch (const std::exception& e) {
        lost(e.what());
    }
}

void Worker::refresh_status() {
    try {
        status_ = parse_status(call(KBD_REQ_STATUS));
        dirty_ = true;
    } catch (const std::exception&) {
    }
}

void Worker::shutdown() {
    if (dev_) try_call(KBD_REQ_RELEASE_ALL);
    if (saved_caps_) host_.set_caps_lock(*std::exchange(saved_caps_, std::nullopt));
    dev_.reset();
}

// ------------------------------------------------------------------ messages

void Worker::handle(Msg m) {
    switch (m.kind) {
        case Msg::Keys:
            kbd_held_ = m.report != Report{};
            if (target_ == Target::Waiting)
                buffer(std::move(m));
            else
                send_nowait(KBD_REQ_KEYBOARD, m.report);
            break;
        case Msg::Media: {
            consumer_held_ = m.usage != 0;
            uint8_t p[] = {uint8_t(m.usage), uint8_t(m.usage >> 8)};
            if (target_ == Target::Waiting)
                buffer(std::move(m));
            else
                send_nowait(KBD_REQ_CONSUMER, p);
            break;
        }
        case Msg::ReleaseAll: release_all(); break;
        case Msg::ModeChanged: mode_changed(m.from, m.to); break;
        case Msg::Pair: pair(m.profile, m.timeout_s, m.label); break;
        case Msg::Passkey: {
            uint32_t c = m.passkey.value_or(0);
            uint8_t p[] = {m.passkey.has_value(), uint8_t(c), uint8_t(c >> 8), uint8_t(c >> 16),
                           uint8_t(c >> 24)};
            try {
                call(KBD_REQ_PASSKEY, p);
            } catch (const std::exception& e) {
                pair_done(false, std::format("Could not send the passkey: {}", e.what()));
            }
            break;
        }
        case Msg::PairCancel: try_call(KBD_REQ_PAIR_CANCEL); break;
        case Msg::Unpair: {
            if (mode_ == Mode::forward(m.profile)) host_.force_mode(Mode::local());
            try {
                call(KBD_REQ_UNPAIR, std::span(&m.profile, 1));
                notify(
                    "Profile unpaired",
                    std::format(
                        "Profile {} is empty. Also remove \"HIDWarp\" from that host's Bluetooth settings.",
                        m.profile + 1),
                    false);
            } catch (const std::exception& e) {
                notify("Unpair failed", e.what(), true);
            }
            refresh_status();
            break;
        }
        case Msg::Pause:
            if (m.on) {
                if (mode_.forwarding()) host_.force_mode(Mode::local());
                if (dev_) try_call(KBD_REQ_RELEASE_ALL);
                dev_.reset();
                status_.reset();
                conn_ = {Conn::Paused};
                dirty_ = true;
                logln("port released");
            } else if (conn_.state == Conn::Paused) {
                conn_ = {Conn::Searching, "resuming"};
                next_connect_ = Clock::now();
                failures_ = 0;
                dirty_ = true;
            }
            break;
        case Msg::Quit: break;
    }
}

void Worker::buffer(Msg m) {
    if (pending_.size() >= PENDING_MAX) pending_.erase(pending_.begin());
    pending_.push_back(std::move(m));
}

// The host is READY: send what was typed while it connected, in order. Acknowledged
// requests with BUSY retry, so a burst cannot overrun the device's BLE buffers.
void Worker::replay_pending() {
    auto q = std::exchange(pending_, {});
    if (q.empty()) return;
    logln("replaying {} report(s) typed while the host connected", q.size());
    for (auto& m : q) {
        if (!dev_) return;
        try {
            if (m.kind == Msg::Keys)
                dev_->keyboard(m.report);
            else
                dev_->consumer(m.usage);
            last_tx_ = Clock::now();
        } catch (const DeviceError& e) {
            logln("replay stopped: {}", e.what());  // e.g. the link dropped again: the rest is stale
            return;
        } catch (const std::exception& e) {
            lost(e.what());
            return;
        }
    }
}

void Worker::release_all() {
    kbd_held_ = consumer_held_ = false;
    pending_.clear();
    if (dev_) try_call(KBD_REQ_RELEASE_ALL);
}

void Worker::mode_changed(Mode from, Mode to) {
    logln("mode {} -> {}", to_string(from), to_string(to));
    mode_ = to;
    target_ = Target::None;
    pending_.clear();
    dirty_ = true;
    if (from.forwarding()) release_all();
    if (!to.forwarding()) {
        if (saved_caps_) host_.set_caps_lock(*std::exchange(saved_caps_, std::nullopt));
        return;
    }
    auto p = uint8_t(to.profile);
    if (!from.forwarding()) saved_caps_ = host_.caps_lock();
    auto refuse = [&](const std::string& why) {
        host_.force_mode(Mode::local());
        notify("Not forwarding", why, true);
    };
    if (!dev_) return refuse("The HIDWarp device is not connected.");
    if (!status_) return refuse("The HIDWarp device did not report its state.");
    if (p >= status_->profiles.size() || !status_->profiles[p].bonded)
        return refuse(std::format("Profile {} has no paired host. Use Pair in the tray menu.", p + 1));
    if (status_->active == p && status_->link == KBD_LINK_READY) {
        target_ = Target::Ready;
        mirror_caps(status_->leds);
        return;
    }
    target_ = Target::Waiting;
    deadline_ = Clock::now() + ready_grace;
    if (status_->active != p) {
        try {
            call(KBD_REQ_SELECT, std::span(&p, 1));
        } catch (const std::exception& e) {
            refuse(std::format("Could not select profile {}: {}", p + 1, e.what()));
        }
    }
}

void Worker::pair(uint8_t profile, uint16_t timeout_s, const std::string& label) {
    // the passkey is typed on Windows, so make sure keys stay here
    if (mode_.forwarding()) host_.force_mode(Mode::local());
    uint8_t p[] = {profile, uint8_t(timeout_s), uint8_t(timeout_s >> 8)};
    try {
        call(KBD_REQ_PAIR_START, p);
        pair_label_.reset();
        if (!label.empty()) pair_label_.emplace(profile, label);
        host_.ui({UiEvent::Pair, {}, {}, {}, false, {PairEvent::Opened, timeout_s}});
    } catch (const std::exception& e) {
        pair_done(false, std::format("Could not open the pairing window: {}", e.what()));
    }
}

void Worker::pair_done(bool ok, std::string text) {
    host_.ui({UiEvent::Pair, {}, {}, {}, false, {PairEvent::Done, 0, {}, ok, std::move(text)}});
}

// ------------------------------------------------------------------ device events

void Worker::poll_device() {
    while (dev_) {
        try {
            auto e = dev_->next_event(0ms);
            if (!e) return;
            event(*e);
        } catch (const std::exception& e) {
            return lost(e.what());
        }
    }
}

void Worker::event(const Event& e) {
    if (e.kind != Event::Log) logln("event: {}", e.str());
    switch (e.kind) {
        case Event::Log:
            if (e.level <= 2) logln("device: [{}] {}", log_level_name(e.level), e.text);
            break;
        case Event::Boot: refresh_status(); break;
        case Event::Link: {
            if (status_) {
                status_->active = e.profile, status_->link = e.link, status_->peer = e.peer;
                if (e.link != KBD_LINK_READY && e.link != KBD_LINK_SECURED) status_->leds = 0;
            }
            dirty_ = true;
            if (e.link == KBD_LINK_CONNECTED && !e.peer.is_zero())
                host_.ui({UiEvent::Pair, {}, {}, {}, false, {PairEvent::HostConnected, 0, e.peer}});
            if (!mode_.forwarding()) break;
            auto p = uint8_t(mode_.profile);
            bool ready = e.profile == p && e.link == KBD_LINK_READY;
            if (target_ == Target::Waiting && ready) {
                target_ = Target::Ready;
                replay_pending();
                mirror_caps(status_ ? status_->leds : 0);
            } else if (target_ == Target::Ready && !ready) {
                host_.force_mode(Mode::local());
                notify("Host disconnected",
                       std::format("{} is {}. Keys go to Windows again.", profile_name(p), link_name(e.link)),
                       true);
            }
            break;
        }
        case Event::ProfileChanged:
            if (status_)
                for (auto& slot : status_->profiles)
                    if (slot.index == e.prof.index) slot = e.prof;
            dirty_ = true;
            break;
        case Event::Leds:
            if (status_) status_->leds = e.leds;
            dirty_ = true;
            if (mode_ == Mode::forward(e.profile)) mirror_caps(e.leds);
            break;
        case Event::PasskeyRequest:
            host_.ui({UiEvent::Pair, {}, {}, {}, false, {PairEvent::PasskeyRequest}});
            break;
        case Event::Pairing:
            if (e.result == KBD_PAIR_OPENED) break;
            if (e.result == KBD_PAIR_SUCCESS) {
                if (auto l = std::exchange(pair_label_, std::nullopt); l && l->first == e.profile) {
                    auto n = std::min<size_t>(l->second.size(), KBD_LABEL_MAX);
                    Bytes pl{e.profile, uint8_t(n)};
                    pl.insert(pl.end(), l->second.begin(), l->second.begin() + n);
                    try_call(KBD_REQ_SET_LABEL, pl);
                }
                refresh_status();
                pair_done(true, std::format("Profile {} is paired.", e.profile + 1));
            } else {
                pair_label_.reset();
                auto text = std::format("Pairing {}", pairing_result_name(e.result));
                if (e.reason) text += std::format(" (reason 0x{:02x})", e.reason);
                refresh_status();
                pair_done(false, text + ".");
            }
            break;
        case Event::Watchdog: logln("device watchdog released keys"); break;
        case Event::Error:
            if (e.active)
                notify("HIDWarp device error", error_name(e.code), true);
            else
                logln("device error cleared: {}", error_name(e.code));
            break;
        default: break;
    }
}

std::string Worker::profile_name(uint8_t p) const {
    std::string label = status_ && p < status_->profiles.size() ? status_->profiles[p].label : "";
    return label.empty() ? std::format("Host {}", p + 1) : std::format("Host {} ({})", p + 1, label);
}

void Worker::mirror_caps(uint8_t leds) {
    bool want = leds & 2;
    if (host_.caps_lock() != want) host_.set_caps_lock(want);
}

// ------------------------------------------------------------------ timers

void Worker::keepalive() {
    if (ping_every_ && (kbd_held_ || consumer_held_) && Clock::now() - last_tx_ >= *ping_every_)
        send_nowait(KBD_REQ_PING, {});
}

void Worker::check_target() {
    if (target_ != Target::Waiting || Clock::now() < deadline_ || !mode_.forwarding()) return;
    auto p = uint8_t(mode_.profile);
    target_ = Target::None;
    if (!pending_.empty()) {
        logln("dropping {} report(s): the host never became ready", pending_.size());
        pending_.clear();
    }
    host_.force_mode(Mode::local());
    notify(
        "Host not reachable",
        std::format("{} did not connect within {} s. Is it on and in range? Keys go to Windows again.",
                    profile_name(p), std::chrono::duration_cast<std::chrono::seconds>(ready_grace).count()),
        true);
}

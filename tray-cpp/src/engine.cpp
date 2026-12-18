#include "engine.h"

#include <algorithm>
#include <format>

static constexpr uint8_t MOD_RCTRL = 0x10;
static constexpr uint8_t USAGE_0 = 0x27;
static constexpr uint8_t USAGE_1 = 0x1E;

static bool is_modifier(uint8_t u) { return u >= 0xE0 && u <= 0xE7; }

std::string to_string(Mode m) { return m.forwarding() ? std::format("Forward({})", m.profile) : "Local"; }

Report make_report(uint8_t mods, std::initializer_list<uint8_t> keys) {
    Report r{mods};
    std::copy_n(keys.begin(), std::min<size_t>(keys.size(), 6), r.begin() + 2);
    return r;
}

Engine::Engine(uint8_t profiles, uint8_t last)
    : last_(std::min<uint8_t>(last, profiles ? profiles - 1 : 0)), profiles_(profiles) {}

bool Engine::remote_held() const {
    return remote_mods_ || !remote_keys_.empty() || !remote_consumer_.empty();
}

Report Engine::report() const {
    Report r{remote_mods_};
    if (remote_keys_.size() > 6)
        std::fill(r.begin() + 2, r.end(), uint8_t(0x01));  // ErrorRollOver
    else
        std::ranges::copy(remote_keys_, r.begin() + 2);
    return r;
}

Actions Engine::set_mode(Mode to) {
    if ((to.forwarding() && to.profile >= profiles_) || to == mode_) return {};
    Mode from = mode_;
    drop_remote();
    mode_ = to;
    if (to.forwarding()) last_ = uint8_t(to.profile);
    return {Action::mode(from, to)};
}

Actions Engine::toggle() { return set_mode(forwarding() ? Mode::local() : Mode::forward(last_)); }

Actions Engine::release_remote() {
    if (!remote_held()) return {};
    drop_remote();
    return {{Action::ReleaseAll}};
}

void Engine::drop_remote() {
    for (auto& r : kbd_)
        if (r == Route::Remote) r = Route::Swallowed;
    for (auto& [_, r] : consumer_)
        if (r == Route::Remote) r = Route::Swallowed;
    remote_keys_.clear();
    remote_mods_ = 0;
    remote_consumer_.clear();
}

Verdict Engine::key(Key key, bool down, uint32_t time_ms) {
    Verdict v;
    switch (key.kind) {
        case Key::Artifact:
        case Key::Unknown: v.block = forwarding(); break;
        case Key::Kbd: {
            auto u = uint8_t(key.usage);
            if (u == HOST_KEY) {
                host_key(down, time_ms, v);
                break;
            }
            if (down && host_.down && !kbd_[u]) {
                host_.used = true;
                if (auto to = hotkey_target(u)) {
                    kbd_[u] = Route::Swallowed;
                    v.block = true;
                    v.actions = set_mode(*to);
                    return v;
                }
                flush_host_key(v);
            }
            kbd_key(u, down, v);
            break;
        }
        case Key::Consumer:
            if (down && host_.down) {
                host_.used = true;
                flush_host_key(v);
            }
            consumer_key(key.usage, down, v);
            break;
    }
    return v;
}

std::optional<Mode> Engine::hotkey_target(uint8_t u) const {
    if (u == USAGE_0) return Mode::local();
    if (u >= USAGE_1 && u - USAGE_1 < profiles_) return Mode::forward(uint8_t(u - USAGE_1));
    return std::nullopt;
}

void Engine::host_key(bool down, uint32_t t, Verdict& v) {
    auto& slot = kbd_[HOST_KEY];
    if (down) {
        if (slot) {
            v.block = *slot != Route::Local;  // auto-repeat
            return;
        }
        host_ = {true, false, t};
        slot = forwarding() ? Route::Deferred : Route::Local;
        v.block = forwarding();
        return;
    }
    bool tap = host_.down && !host_.used && t - host_.t0 <= tap_ms;
    host_.down = false;
    auto r = std::exchange(slot, std::nullopt);
    if (r == Route::Remote) {
        remote_mods_ &= ~MOD_RCTRL;
        v.actions.push_back(Action::rep(report()));
        v.block = true;
    } else if (r == Route::Deferred || r == Route::Swallowed) {
        v.block = true;
    }
    if (tap) std::ranges::copy(toggle(), std::back_inserter(v.actions));
}

// The host key turned out to be part of a chord: send it to the host if it was held back.
void Engine::flush_host_key(Verdict& v) {
    auto& slot = kbd_[HOST_KEY];
    if (slot != Route::Deferred) return;
    if (forwarding()) {
        slot = Route::Remote;
        remote_mods_ |= MOD_RCTRL;
        v.actions.push_back(Action::rep(report()));
    } else {
        slot = Route::Swallowed;  // switched to local while held back: Windows never saw it go down
    }
}

void Engine::kbd_key(uint8_t u, bool down, Verdict& v) {
    auto& slot = kbd_[u];
    if (down) {
        if (slot) {
            v.block = *slot != Route::Local;  // auto-repeat: the host repeats on its own
            return;
        }
        if (!forwarding()) {
            slot = Route::Local;
            return;
        }
        slot = Route::Remote;
        if (is_modifier(u))
            remote_mods_ |= 1 << (u - 0xE0);
        else
            remote_keys_.push_back(u);
        v.block = true;
        v.actions.push_back(Action::rep(report()));
        return;
    }
    auto r = std::exchange(slot, std::nullopt);
    if (r == Route::Remote) {
        if (is_modifier(u))
            remote_mods_ &= ~(1 << (u - 0xE0));
        else
            std::erase(remote_keys_, u);
        v.block = true;
        v.actions.push_back(Action::rep(report()));
    } else if (r == Route::Swallowed || r == Route::Deferred) {
        v.block = true;
    }  // Local, or a key that was already down when the app started: pass
}

void Engine::consumer_key(uint16_t u, bool down, Verdict& v) {
    auto it = std::ranges::find(consumer_, u, &std::pair<uint16_t, Route>::first);
    if (down) {
        if (it != consumer_.end()) {
            v.block = it->second != Route::Local;
            return;
        }
        if (!forwarding()) {
            consumer_.emplace_back(u, Route::Local);
            return;
        }
        consumer_.emplace_back(u, Route::Remote);
        remote_consumer_.push_back(u);
        v.block = true;
        v.actions.push_back(Action::consumer(u));
        return;
    }
    if (it == consumer_.end()) return;
    Route route = it->second;
    consumer_.erase(it);
    if (route == Route::Remote) {
        std::erase(remote_consumer_, u);
        v.block = true;
        v.actions.push_back(Action::consumer(remote_consumer_.empty() ? 0 : remote_consumer_.back()));
    } else if (route != Route::Local) {
        v.block = true;
    }
}

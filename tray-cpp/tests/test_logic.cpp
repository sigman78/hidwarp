// Tests for the platform-free parts: scan codes, routing engine, icon art.
#include <algorithm>
#include <numeric>

#include "../src/engine.h"
#include "../src/icon.h"
#include "../src/scancode.h"
#include "test.h"

// ------------------------------------------------------------------ scan codes

static Key K(uint8_t u) { return Key::kbd(u); }

TEST(letters_digits_follow_position) {
    CHECK_EQ(map_scancode(0x10, false, 0), K(0x14));  // Q
    CHECK_EQ(map_scancode(0x1E, false, 0), K(0x04));  // A
    CHECK_EQ(map_scancode(0x2C, false, 0), K(0x1D));  // Z
    CHECK_EQ(map_scancode(0x32, false, 0), K(0x10));  // M
    CHECK_EQ(map_scancode(0x02, false, 0), K(0x1E));  // 1
    CHECK_EQ(map_scancode(0x0A, false, 0), K(0x26));  // 9
    CHECK_EQ(map_scancode(0x0B, false, 0), K(0x27));  // 0
}

TEST(every_letter_maps_to_a_distinct_usage) {
    const uint8_t scans[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1E, 0x1F, 0x20,
                             0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32};
    std::vector<int> seen;
    for (auto s : scans) {
        auto k = map_scancode(s, false, 0);
        CHECK_MSG(k.kind == Key::Kbd, "{:#x} -> {}", s, to_string(k));
        seen.push_back(k.usage);
    }
    std::ranges::sort(seen);
    std::vector<int> want(26);
    std::iota(want.begin(), want.end(), 0x04);
    CHECK(seen == want);
}

TEST(function_keys) {
    CHECK_EQ(map_scancode(0x3B, false, 0), K(0x3A));  // F1
    CHECK_EQ(map_scancode(0x44, false, 0), K(0x43));  // F10
    CHECK_EQ(map_scancode(0x57, false, 0), K(0x44));  // F11
    CHECK_EQ(map_scancode(0x58, false, 0), K(0x45));  // F12
    CHECK_EQ(map_scancode(0x64, false, 0), K(0x68));  // F13
    CHECK_EQ(map_scancode(0x6E, false, 0), K(0x72));  // F23
    CHECK_EQ(map_scancode(0x76, false, 0), K(0x73));  // F24
}

TEST(modifiers_left_and_right) {
    CHECK_EQ(map_scancode(0x1D, false, 0xA2), K(0xE0));
    CHECK_EQ(map_scancode(0x2A, false, 0xA0), K(0xE1));
    CHECK_EQ(map_scancode(0x38, false, 0xA4), K(0xE2));
    CHECK_EQ(map_scancode(0x5B, true, 0x5B), K(0xE3));
    CHECK_EQ(map_scancode(0x1D, true, 0xA3), K(0xE4));
    CHECK_EQ(map_scancode(0x36, false, 0xA1), K(0xE5));
    CHECK_EQ(map_scancode(0x38, true, 0xA5), K(0xE6));
    CHECK_EQ(map_scancode(0x5C, true, 0x5C), K(0xE7));
}

TEST(extended_navigation_differs_from_keypad) {
    CHECK_EQ(map_scancode(0x47, true, 0), K(0x4A));   // Home
    CHECK_EQ(map_scancode(0x47, false, 0), K(0x5F));  // Keypad 7
    CHECK_EQ(map_scancode(0x1C, true, 0), K(0x58));   // Keypad Enter
    CHECK_EQ(map_scancode(0x1C, false, 0), K(0x28));  // Enter
    CHECK_EQ(map_scancode(0x35, true, 0), K(0x54));   // Keypad /
    CHECK_EQ(map_scancode(0x53, true, 0), K(0x4C));   // Delete
}

TEST(odd_keys) {
    CHECK_EQ(map_scancode(0x45, false, VK_PAUSE_), K(0x48));
    CHECK_EQ(map_scancode(0x45, true, VK_NUMLOCK_), K(0x53));
    CHECK_EQ(map_scancode(0x45, false, VK_NUMLOCK_), K(0x53));
    CHECK_EQ(map_scancode(0x37, true, 0x2C), K(0x46));   // PrintScreen
    CHECK_EQ(map_scancode(0x54, false, 0x2C), K(0x46));  // Alt+PrintScreen
    CHECK_EQ(map_scancode(0x46, true, 0x03), K(0x48));   // Ctrl+Break
    CHECK_EQ(map_scancode(0x56, false, 0xE2), K(0x64));  // ISO extra key
}

TEST(artifacts) {
    CHECK_EQ(map_scancode(0x21D, false, 0xA2), Key{Key::Artifact});  // AltGr's fake LCtrl
    CHECK_EQ(map_scancode(0x2A, true, 0xA0), Key{Key::Artifact});    // fake LShift
    CHECK_EQ(map_scancode(0x36, true, 0xA1), Key{Key::Artifact});    // fake RShift
}

TEST(media_keys_are_consumer_usages) {
    CHECK_EQ(map_scancode(0x30, true, 0xAF), Key::consumer(0xE9));  // volume up
    CHECK_EQ(map_scancode(0x2E, true, 0xAE), Key::consumer(0xEA));
    CHECK_EQ(map_scancode(0x20, true, 0xAD), Key::consumer(0xE2));
    CHECK_EQ(map_scancode(0x22, true, 0xB3), Key::consumer(0xCD));
    CHECK_EQ(map_scancode(0x5E, true, 0), Key{});  // power: not forwarded
}

// ------------------------------------------------------------------ engine

static const Key A = K(0x04), B = K(0x05), C = K(0x06), LSHIFT = K(0xE1), LCTRL = K(0xE0),
                 RCTRL = K(HOST_KEY), K0 = K(0x27), K1 = K(0x1E), K2 = K(0x1F), K4 = K(0x21),
                 VOLUP = Key::consumer(0xE9);

static Action rep(uint8_t mods, std::initializer_list<uint8_t> keys) {
    return Action::rep(make_report(mods, keys));
}
static Verdict pass() { return {}; }
static Verdict blocked(Actions a = {}) { return {true, std::move(a)}; }
static Engine fwd() {  // engine already forwarding to profile 0
    Engine e(3, 0);
    e.set_mode(Mode::forward(0));
    return e;
}
static const Mode LOCAL = Mode::local();
static Mode F(uint8_t p) { return Mode::forward(p); }

TEST(local_mode_passes_everything) {
    Engine e(3, 0);
    CHECK_EQ(e.key(A, true, 0), pass());
    CHECK_EQ(e.key(A, true, 30), pass());  // repeat
    CHECK_EQ(e.key(A, false, 50), pass());
    CHECK_EQ(e.key(VOLUP, true, 60), pass());
    CHECK_EQ(e.key(VOLUP, false, 70), pass());
    CHECK_EQ(e.key(Key{}, true, 80), pass());
}

TEST(forwarding_sends_full_state_and_blocks) {
    auto e = fwd();
    CHECK_EQ(e.key(LSHIFT, true, 0), blocked({rep(0x02, {})}));
    CHECK_EQ(e.key(A, true, 10), blocked({rep(0x02, {0x04})}));
    CHECK_EQ(e.key(A, true, 40), blocked());  // auto-repeat: nothing sent
    CHECK_EQ(e.key(B, true, 50), blocked({rep(0x02, {0x04, 0x05})}));
    CHECK_EQ(e.key(A, false, 60), blocked({rep(0x02, {0x05})}));
    CHECK_EQ(e.key(LSHIFT, false, 70), blocked({rep(0, {0x05})}));
    CHECK_EQ(e.key(B, false, 80), blocked({rep(0, {})}));
    CHECK(!e.remote_held());
    CHECK_EQ(e.key(Key{}, true, 90), blocked());
    CHECK_EQ(e.key(Key{Key::Artifact}, true, 90), blocked());
}

TEST(rollover_past_six_keys) {
    auto e = fwd();
    for (uint8_t u = 0x04; u < 0x0A; u++) e.key(K(u), true, 0);
    CHECK(e.key(K(0x0A), true, 0).actions == Actions{Action::rep({0, 0, 1, 1, 1, 1, 1, 1})});
    CHECK(e.key(K(0x04), false, 0).actions == Actions{rep(0, {0x05, 0x06, 0x07, 0x08, 0x09, 0x0A})});
}

TEST(keys_held_before_forwarding_finish_locally) {
    Engine e(3, 0);
    CHECK_EQ(e.key(LSHIFT, true, 0), pass());
    e.set_mode(F(0));
    CHECK_EQ(e.key(LSHIFT, true, 30), pass());                // its auto-repeat stays local too
    CHECK_EQ(e.key(A, true, 40), blocked({rep(0, {0x04})}));  // host never saw Shift
    CHECK_EQ(e.key(LSHIFT, false, 50), pass());               // the up reaches Windows
    CHECK_EQ(e.key(A, false, 60), blocked({rep(0, {})}));
}

TEST(keys_held_on_host_are_dropped_on_mode_change_and_their_ups_swallowed) {
    auto e = fwd();
    e.key(LCTRL, true, 0);
    e.key(A, true, 10);
    CHECK(e.set_mode(LOCAL) == Actions{Action::mode(F(0), LOCAL)});
    CHECK(!e.remote_held());
    CHECK_EQ(e.key(A, true, 20), blocked());  // repeat of a dropped key
    CHECK_EQ(e.key(A, false, 30), blocked());
    CHECK_EQ(e.key(LCTRL, false, 40), blocked());
    CHECK_EQ(e.key(A, true, 50), pass());  // fresh presses are local now
}

TEST(host_key_tap_toggles_and_is_never_forwarded) {
    Engine e(3, 1);
    // local: RCtrl reaches Windows, the tap toggles to the last profile
    CHECK_EQ(e.key(RCTRL, true, 0), pass());
    auto v = e.key(RCTRL, false, 100);
    CHECK(!v.block);
    CHECK(v.actions == Actions{Action::mode(LOCAL, F(1))});
    // forwarding: RCtrl is held back, the tap toggles back, the host sees nothing
    CHECK_EQ(e.key(RCTRL, true, 1000), blocked());
    CHECK_EQ(e.key(RCTRL, true, 1030), blocked());  // repeat
    CHECK_EQ(e.key(RCTRL, false, 1100), blocked({Action::mode(F(1), LOCAL)}));
}

TEST(long_host_key_press_is_not_a_tap) {
    auto e = fwd();
    e.key(RCTRL, true, 0);
    CHECK_EQ(e.key(RCTRL, false, 1000), blocked());
    CHECK_EQ(e.mode(), F(0));
}

TEST(host_key_chord_reaches_the_host) {
    auto e = fwd();
    CHECK_EQ(e.key(RCTRL, true, 0), blocked());
    CHECK_EQ(e.key(C, true, 50), blocked({rep(0x10, {}), rep(0x10, {0x06})}));
    CHECK_EQ(e.key(C, false, 60), blocked({rep(0x10, {})}));
    CHECK_EQ(e.key(RCTRL, false, 70), blocked({rep(0, {})}));
    CHECK_EQ(e.mode(), F(0));  // a chord is not a tap
}

TEST(host_key_digits_select_profiles) {
    Engine e(3, 0);
    CHECK_EQ(e.key(RCTRL, true, 0), pass());
    CHECK_EQ(e.key(K2, true, 10), blocked({Action::mode(LOCAL, F(1))}));
    CHECK_EQ(e.key(K2, false, 20), blocked());  // digit never leaks
    CHECK_EQ(e.key(RCTRL, false, 30), pass());  // went down locally, comes up locally
    CHECK_EQ(e.mode(), F(1));
    CHECK_EQ(e.last_profile(), 1);

    // forwarding: RCtrl+1 switches profile, RCtrl+0 goes local, host sees no Ctrl
    CHECK_EQ(e.key(RCTRL, true, 100), blocked());
    CHECK(e.key(K1, true, 110).actions == Actions{Action::mode(F(1), F(0))});
    e.key(K1, false, 120);
    CHECK(e.key(K0, true, 130).actions == Actions{Action::mode(F(0), LOCAL)});
    e.key(K0, false, 140);
    CHECK_EQ(e.key(RCTRL, false, 150), blocked());  // held back: Windows never saw it
    CHECK_EQ(e.mode(), LOCAL);
    // a digit beyond the profile count is an ordinary chord
    CHECK_EQ(e.key(RCTRL, true, 200), pass());
    CHECK_EQ(e.key(K4, true, 210), pass());
}

TEST(selecting_the_current_profile_is_a_no_op) {
    auto e = fwd();
    e.key(RCTRL, true, 0);
    CHECK_EQ(e.key(K1, true, 10), blocked());
    CHECK_EQ(e.mode(), F(0));
}

TEST(media_keys_forward_as_consumer_usages) {
    auto e = fwd();
    CHECK_EQ(e.key(VOLUP, true, 0), blocked({Action::consumer(0xE9)}));
    CHECK_EQ(e.key(VOLUP, true, 30), blocked());  // repeat
    CHECK_EQ(e.key(VOLUP, false, 40), blocked({Action::consumer(0)}));
}

TEST(release_remote_keeps_mode) {
    auto e = fwd();
    e.key(A, true, 0);
    CHECK(e.release_remote() == Actions{{Action::ReleaseAll}});
    CHECK(e.release_remote().empty());
    CHECK_EQ(e.mode(), F(0));
    CHECK_EQ(e.key(A, false, 10), blocked());  // the stale up is swallowed
}

TEST(out_of_range_profile_is_ignored) {
    Engine e(3, 0);
    CHECK(e.set_mode(F(3)).empty());
    CHECK_EQ(e.mode(), LOCAL);
}

TEST(up_without_down_passes) {
    auto e = fwd();
    CHECK_EQ(e.key(A, false, 0), pass());
    CHECK_EQ(e.key(VOLUP, false, 0), pass());
}

// ------------------------------------------------------------------ icon

TEST(icon_filled_and_outlined) {
    for (int size : {16, 20, 24, 32}) {
        auto f = render_icon({Look::Forward, 1, true}, size);
        CHECK_MSG(f.alpha(size / 2, 1) == 255, "edge filled at {}", size);
        CHECK_MSG(f.alpha(0, 0) == 0, "rounded corner at {}", size);
        auto o = render_icon({Look::Forward, 1, false}, size);
        CHECK_MSG(o.alpha(size / 2, 0) == 255, "outline at {}", size);
        CHECK_MSG(o.alpha(1, size / 2 + size / 4) == 255, "outline side at {}", size);
        CHECK_MSG(o.alpha(size / 2 - size / 3, size / 2) == 0, "hollow inside at {}", size);
    }
}

TEST(icon_digit_is_drawn_in_white_on_colour) {
    auto c = render_icon({Look::Forward, 0, true}, 16);
    int whites = 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) whites += c.rgb(x, y) == Rgb{0xFF, 0xFF, 0xFF};
    CHECK_EQ(whites, 10 * 4);  // "1" in the 5x7 font has 10 pixels, scaled 2x2 at 16 px
}

TEST(icon_local_uses_grey_with_keys) {
    auto c = render_icon({Look::Local}, 32);
    CHECK(c.rgb(2, 16) == (Rgb{0x80, 0x86, 0x8E}));
    bool white = false;
    for (int x = 0; x < 32; x++) white |= c.rgb(x, 14) == Rgb{0xFF, 0xFF, 0xFF};
    CHECK(white);
}

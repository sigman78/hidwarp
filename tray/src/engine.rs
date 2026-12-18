//! Key routing: decides, for every physical key event, whether it stays on Windows or goes to
//! the BLE host, and keeps the host's key state.
//!
//! Rules:
//! * A key goes to the side that is active when it goes **down**, and its key-up follows it
//!   there. Modifiers never stick on either side when the mode changes mid-chord.
//! * **Right Ctrl is the host key.** Tapped alone it toggles local ↔ the last profile; held
//!   with `1`..`3` it forwards to that profile, with `0` it returns to local. Hotkeys are never
//!   forwarded. While forwarding, Right Ctrl is held back from the host until another key
//!   shows it is a normal Ctrl chord. While local it reaches Windows at once (a lone RCtrl
//!   tap is harmless there).
//! * Leaving a forwarding target drops every key held on the host. Their key-ups are then
//!   swallowed.
//!
//! This module has no platform code, so it is unit-tested on any OS.

use crate::scancode::Key;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    Local,
    /// Forwarding to profile index 0..
    Forward(u8),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Action {
    /// Send this boot-keyboard report to the host.
    Report([u8; 8]),
    /// Send this consumer usage (0 = released).
    Consumer(u16),
    /// The mode changed. Keys held on the host have been dropped from the state; the
    /// receiver releases them on the device and selects the new profile.
    ModeChanged { from: Mode, to: Mode },
    /// Keys held on the host were dropped without a mode change (e.g. secure desktop).
    ReleaseAll,
}

#[derive(Debug, Default, PartialEq, Eq)]
pub struct Verdict {
    /// Swallow the event: Windows never sees it.
    pub block: bool,
    pub actions: Vec<Action>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Route {
    Local,
    Remote,
    /// Down was swallowed (hotkey digit, or the host was released under it); swallow the up.
    Swallowed,
    /// The host key, held back from the host until it turns out to be a chord.
    Deferred,
}

pub const HOST_KEY: u8 = 0xE4; // Right Ctrl
const MOD_RCTRL: u8 = 0x10;
const USAGE_0: u8 = 0x27;
const USAGE_1: u8 = 0x1E;

#[derive(Debug, Default)]
struct HostKey {
    down: bool,
    used: bool,
    t0: u32,
}

pub struct Engine {
    mode: Mode,
    last: u8,
    profiles: u8,
    kbd: [Option<Route>; 256],
    consumer: Vec<(u16, Route)>,
    remote_keys: Vec<u8>,
    remote_mods: u8,
    remote_consumer: Vec<u16>,
    host: HostKey,
    /// A host-key press longer than this is not a tap.
    pub tap_ms: u32,
}

impl Engine {
    pub fn new(profiles: u8, last: u8) -> Engine {
        Engine {
            mode: Mode::Local,
            last: last.min(profiles.saturating_sub(1)),
            profiles,
            kbd: [None; 256],
            consumer: Vec::new(),
            remote_keys: Vec::new(),
            remote_mods: 0,
            remote_consumer: Vec::new(),
            host: HostKey::default(),
            tap_ms: 400,
        }
    }

    #[cfg(test)]
    pub fn mode(&self) -> Mode {
        self.mode
    }

    /// The profile a host-key tap forwards to.
    #[cfg(test)]
    pub fn last_profile(&self) -> u8 {
        self.last
    }

    pub fn forwarding(&self) -> bool {
        matches!(self.mode, Mode::Forward(_))
    }

    /// True while any key or modifier is held on the host.
    pub fn remote_held(&self) -> bool {
        self.remote_mods != 0 || !self.remote_keys.is_empty() || !self.remote_consumer.is_empty()
    }

    /// The report describing the host's current key state.
    pub fn report(&self) -> [u8; 8] {
        let mut r = [0u8; 8];
        r[0] = self.remote_mods;
        if self.remote_keys.len() > 6 {
            r[2..].fill(0x01); // ErrorRollOver
        } else {
            r[2..2 + self.remote_keys.len()].copy_from_slice(&self.remote_keys);
        }
        r
    }

    /// Changes the mode from outside (menu, device lost, session lock).
    pub fn set_mode(&mut self, to: Mode) -> Vec<Action> {
        let to = match to {
            Mode::Forward(p) if p >= self.profiles => return Vec::new(),
            m => m,
        };
        if to == self.mode {
            return Vec::new();
        }
        let from = self.mode;
        self.drop_remote();
        self.mode = to;
        if let Mode::Forward(p) = to {
            self.last = p;
        }
        vec![Action::ModeChanged { from, to }]
    }

    pub fn toggle(&mut self) -> Vec<Action> {
        match self.mode {
            Mode::Local => self.set_mode(Mode::Forward(self.last)),
            Mode::Forward(_) => self.set_mode(Mode::Local),
        }
    }

    /// Drops every key held on the host (e.g. the secure desktop took the keyboard, so their
    /// key-ups will never arrive). Stays in the current mode.
    pub fn release_remote(&mut self) -> Vec<Action> {
        if !self.remote_held() {
            return Vec::new();
        }
        self.drop_remote();
        vec![Action::ReleaseAll]
    }

    fn drop_remote(&mut self) {
        for r in self.kbd.iter_mut().flatten() {
            if *r == Route::Remote {
                *r = Route::Swallowed;
            }
        }
        for (_, r) in self.consumer.iter_mut() {
            if *r == Route::Remote {
                *r = Route::Swallowed;
            }
        }
        self.remote_keys.clear();
        self.remote_mods = 0;
        self.remote_consumer.clear();
    }

    /// One physical (not injected) key event. `time_ms` is the event timestamp.
    pub fn key(&mut self, key: Key, down: bool, time_ms: u32) -> Verdict {
        let mut v = Verdict::default();
        match key {
            Key::Artifact | Key::Unknown => v.block = self.forwarding(),
            Key::Kbd(HOST_KEY) => self.host_key(down, time_ms, &mut v),
            Key::Kbd(u) => {
                if down && self.host.down && self.kbd[u as usize].is_none() {
                    self.host.used = true;
                    if let Some(to) = self.hotkey_target(u) {
                        self.kbd[u as usize] = Some(Route::Swallowed);
                        v.block = true;
                        v.actions = self.set_mode(to);
                        return v;
                    }
                    self.flush_host_key(&mut v);
                }
                self.kbd_key(u, down, &mut v);
            }
            Key::Consumer(u) => {
                if down && self.host.down {
                    self.host.used = true;
                    self.flush_host_key(&mut v);
                }
                self.consumer_key(u, down, &mut v);
            }
        }
        v
    }

    fn hotkey_target(&self, u: u8) -> Option<Mode> {
        if u == USAGE_0 {
            return Some(Mode::Local);
        }
        let n = u.checked_sub(USAGE_1)?;
        (n < self.profiles).then_some(Mode::Forward(n))
    }

    fn host_key(&mut self, down: bool, t: u32, v: &mut Verdict) {
        let slot = HOST_KEY as usize;
        if down {
            match self.kbd[slot] {
                Some(r) => v.block = r != Route::Local, // auto-repeat
                None => {
                    self.host = HostKey { down: true, used: false, t0: t };
                    if self.forwarding() {
                        self.kbd[slot] = Some(Route::Deferred);
                        v.block = true;
                    } else {
                        self.kbd[slot] = Some(Route::Local);
                    }
                }
            }
            return;
        }
        let tap = self.host.down && !self.host.used && t.wrapping_sub(self.host.t0) <= self.tap_ms;
        self.host.down = false;
        match self.kbd[slot].take() {
            Some(Route::Remote) => {
                self.remote_mods &= !MOD_RCTRL;
                v.actions.push(Action::Report(self.report()));
                v.block = true;
            }
            Some(Route::Deferred) | Some(Route::Swallowed) => v.block = true,
            Some(Route::Local) | None => {}
        }
        if tap {
            v.actions.extend(self.toggle());
        }
    }

    /// The host key turned out to be part of a chord: send it to the host if it was held back.
    fn flush_host_key(&mut self, v: &mut Verdict) {
        let slot = HOST_KEY as usize;
        if self.kbd[slot] != Some(Route::Deferred) {
            return;
        }
        if self.forwarding() {
            self.kbd[slot] = Some(Route::Remote);
            self.remote_mods |= MOD_RCTRL;
            v.actions.push(Action::Report(self.report()));
        } else {
            // switched to local while it was held back: Windows never saw it go down
            self.kbd[slot] = Some(Route::Swallowed);
        }
    }

    fn kbd_key(&mut self, u: u8, down: bool, v: &mut Verdict) {
        let slot = u as usize;
        if down {
            if let Some(r) = self.kbd[slot] {
                v.block = r != Route::Local; // auto-repeat: the host repeats on its own
                return;
            }
            if !self.forwarding() {
                self.kbd[slot] = Some(Route::Local);
                return;
            }
            self.kbd[slot] = Some(Route::Remote);
            if (0xE0..=0xE7).contains(&u) {
                self.remote_mods |= 1 << (u - 0xE0);
            } else {
                self.remote_keys.push(u);
            }
            v.block = true;
            v.actions.push(Action::Report(self.report()));
            return;
        }
        match self.kbd[slot].take() {
            Some(Route::Remote) => {
                if (0xE0..=0xE7).contains(&u) {
                    self.remote_mods &= !(1 << (u - 0xE0));
                } else {
                    self.remote_keys.retain(|&k| k != u);
                }
                v.block = true;
                v.actions.push(Action::Report(self.report()));
            }
            Some(Route::Swallowed) | Some(Route::Deferred) => v.block = true,
            // Local, or a key that was already down when the app started
            Some(Route::Local) | None => {}
        }
    }

    fn consumer_key(&mut self, u: u16, down: bool, v: &mut Verdict) {
        let pos = self.consumer.iter().position(|(k, _)| *k == u);
        if down {
            if let Some(i) = pos {
                v.block = self.consumer[i].1 != Route::Local;
                return;
            }
            if !self.forwarding() {
                self.consumer.push((u, Route::Local));
                return;
            }
            self.consumer.push((u, Route::Remote));
            self.remote_consumer.push(u);
            v.block = true;
            v.actions.push(Action::Consumer(u));
            return;
        }
        let Some(i) = pos else { return };
        let (_, route) = self.consumer.remove(i);
        match route {
            Route::Remote => {
                self.remote_consumer.retain(|&k| k != u);
                v.block = true;
                v.actions.push(Action::Consumer(self.remote_consumer.last().copied().unwrap_or(0)));
            }
            Route::Swallowed | Route::Deferred => v.block = true,
            Route::Local => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Action::*;

    const A: Key = Key::Kbd(0x04);
    const B: Key = Key::Kbd(0x05);
    const C: Key = Key::Kbd(0x06);
    const LSHIFT: Key = Key::Kbd(0xE1);
    const LCTRL: Key = Key::Kbd(0xE0);
    const RCTRL: Key = Key::Kbd(HOST_KEY);
    const K0: Key = Key::Kbd(0x27);
    const K1: Key = Key::Kbd(0x1E);
    const K2: Key = Key::Kbd(0x1F);
    const K4: Key = Key::Kbd(0x21);
    const VOLUP: Key = Key::Consumer(0xE9);

    fn rep(mods: u8, keys: &[u8]) -> Action {
        Report(hidwarp::keys::report(mods, keys))
    }

    /// Engine already forwarding to profile 0.
    fn fwd() -> Engine {
        let mut e = Engine::new(3, 0);
        e.set_mode(Mode::Forward(0));
        e
    }

    fn pass() -> Verdict {
        Verdict { block: false, actions: vec![] }
    }

    fn blocked(actions: Vec<Action>) -> Verdict {
        Verdict { block: true, actions }
    }

    #[test]
    fn local_mode_passes_everything() {
        let mut e = Engine::new(3, 0);
        assert_eq!(e.key(A, true, 0), pass());
        assert_eq!(e.key(A, true, 30), pass()); // repeat
        assert_eq!(e.key(A, false, 50), pass());
        assert_eq!(e.key(VOLUP, true, 60), pass());
        assert_eq!(e.key(VOLUP, false, 70), pass());
        assert_eq!(e.key(Key::Unknown, true, 80), pass());
    }

    #[test]
    fn forwarding_sends_full_state_and_blocks() {
        let mut e = fwd();
        assert_eq!(e.key(LSHIFT, true, 0), blocked(vec![rep(0x02, &[])]));
        assert_eq!(e.key(A, true, 10), blocked(vec![rep(0x02, &[0x04])]));
        assert_eq!(e.key(A, true, 40), blocked(vec![])); // auto-repeat: nothing sent
        assert_eq!(e.key(B, true, 50), blocked(vec![rep(0x02, &[0x04, 0x05])]));
        assert_eq!(e.key(A, false, 60), blocked(vec![rep(0x02, &[0x05])]));
        assert_eq!(e.key(LSHIFT, false, 70), blocked(vec![rep(0, &[0x05])]));
        assert_eq!(e.key(B, false, 80), blocked(vec![rep(0, &[])]));
        assert!(!e.remote_held());
        assert_eq!(e.key(Key::Unknown, true, 90), blocked(vec![]));
        assert_eq!(e.key(Key::Artifact, true, 90), blocked(vec![]));
    }

    #[test]
    fn rollover_past_six_keys() {
        let mut e = fwd();
        for u in 0x04..0x0A {
            e.key(Key::Kbd(u), true, 0);
        }
        let v = e.key(Key::Kbd(0x0A), true, 0);
        assert_eq!(v.actions, vec![Report([0, 0, 1, 1, 1, 1, 1, 1])]);
        let v = e.key(Key::Kbd(0x04), false, 0);
        assert_eq!(v.actions, vec![rep(0, &[0x05, 0x06, 0x07, 0x08, 0x09, 0x0A])]);
    }

    #[test]
    fn keys_held_before_forwarding_finish_locally() {
        let mut e = Engine::new(3, 0);
        assert_eq!(e.key(LSHIFT, true, 0), pass());
        e.set_mode(Mode::Forward(0));
        assert_eq!(e.key(LSHIFT, true, 30), pass()); // its auto-repeat stays local too
        assert_eq!(e.key(A, true, 40), blocked(vec![rep(0, &[0x04])])); // host never saw Shift
        assert_eq!(e.key(LSHIFT, false, 50), pass()); // the up reaches Windows
        assert_eq!(e.key(A, false, 60), blocked(vec![rep(0, &[])]));
    }

    #[test]
    fn keys_held_on_host_are_dropped_on_mode_change_and_their_ups_swallowed() {
        let mut e = fwd();
        e.key(LCTRL, true, 0);
        e.key(A, true, 10);
        let acts = e.set_mode(Mode::Local);
        assert_eq!(acts, vec![ModeChanged { from: Mode::Forward(0), to: Mode::Local }]);
        assert!(!e.remote_held());
        assert_eq!(e.key(A, true, 20), blocked(vec![])); // repeat of a dropped key
        assert_eq!(e.key(A, false, 30), blocked(vec![]));
        assert_eq!(e.key(LCTRL, false, 40), blocked(vec![]));
        // fresh presses are local now
        assert_eq!(e.key(A, true, 50), pass());
    }

    #[test]
    fn host_key_tap_toggles_and_is_never_forwarded() {
        let mut e = Engine::new(3, 1);
        // local: RCtrl reaches Windows, the tap toggles to the last profile
        assert_eq!(e.key(RCTRL, true, 0), pass());
        let v = e.key(RCTRL, false, 100);
        assert!(!v.block);
        assert_eq!(v.actions, vec![ModeChanged { from: Mode::Local, to: Mode::Forward(1) }]);
        // forwarding: RCtrl is held back, the tap toggles back, the host sees nothing
        assert_eq!(e.key(RCTRL, true, 1000), blocked(vec![]));
        assert_eq!(e.key(RCTRL, true, 1030), blocked(vec![])); // repeat
        let v = e.key(RCTRL, false, 1100);
        assert_eq!(v, blocked(vec![ModeChanged { from: Mode::Forward(1), to: Mode::Local }]));
    }

    #[test]
    fn long_host_key_press_is_not_a_tap() {
        let mut e = fwd();
        e.key(RCTRL, true, 0);
        assert_eq!(e.key(RCTRL, false, 1000), blocked(vec![]));
        assert_eq!(e.mode(), Mode::Forward(0));
    }

    #[test]
    fn host_key_chord_reaches_the_host() {
        let mut e = fwd();
        assert_eq!(e.key(RCTRL, true, 0), blocked(vec![]));
        assert_eq!(e.key(C, true, 50), blocked(vec![rep(0x10, &[]), rep(0x10, &[0x06])]));
        assert_eq!(e.key(C, false, 60), blocked(vec![rep(0x10, &[])]));
        assert_eq!(e.key(RCTRL, false, 70), blocked(vec![rep(0, &[])]));
        assert_eq!(e.mode(), Mode::Forward(0)); // a chord is not a tap
    }

    #[test]
    fn host_key_digits_select_profiles() {
        let mut e = Engine::new(3, 0);
        assert_eq!(e.key(RCTRL, true, 0), pass());
        let v = e.key(K2, true, 10);
        assert_eq!(v, blocked(vec![ModeChanged { from: Mode::Local, to: Mode::Forward(1) }]));
        assert_eq!(e.key(K2, false, 20), blocked(vec![])); // digit never leaks
        assert_eq!(e.key(RCTRL, false, 30), pass()); // went down locally, comes up locally
        assert_eq!(e.mode(), Mode::Forward(1));
        assert_eq!(e.last_profile(), 1);

        // forwarding: RCtrl+1 switches profile, RCtrl+0 goes local, host sees no Ctrl
        assert_eq!(e.key(RCTRL, true, 100), blocked(vec![]));
        let v = e.key(K1, true, 110);
        assert_eq!(v.actions, vec![ModeChanged { from: Mode::Forward(1), to: Mode::Forward(0) }]);
        e.key(K1, false, 120);
        let v = e.key(K0, true, 130);
        assert_eq!(v.actions, vec![ModeChanged { from: Mode::Forward(0), to: Mode::Local }]);
        e.key(K0, false, 140);
        assert_eq!(e.key(RCTRL, false, 150), blocked(vec![])); // held back: Windows never saw it
        assert_eq!(e.mode(), Mode::Local);
        // a digit beyond the profile count is an ordinary chord
        assert_eq!(e.key(RCTRL, true, 200), pass());
        assert_eq!(e.key(K4, true, 210), pass());
    }

    #[test]
    fn selecting_the_current_profile_is_a_no_op() {
        let mut e = fwd();
        e.key(RCTRL, true, 0);
        assert_eq!(e.key(K1, true, 10), blocked(vec![]));
        assert_eq!(e.mode(), Mode::Forward(0));
    }

    #[test]
    fn media_keys_forward_as_consumer_usages() {
        let mut e = fwd();
        assert_eq!(e.key(VOLUP, true, 0), blocked(vec![Consumer(0xE9)]));
        assert_eq!(e.key(VOLUP, true, 30), blocked(vec![])); // repeat
        assert_eq!(e.key(VOLUP, false, 40), blocked(vec![Consumer(0)]));
    }

    #[test]
    fn release_remote_keeps_mode() {
        let mut e = fwd();
        e.key(A, true, 0);
        assert_eq!(e.release_remote(), vec![ReleaseAll]);
        assert_eq!(e.release_remote(), vec![]);
        assert_eq!(e.mode(), Mode::Forward(0));
        assert_eq!(e.key(A, false, 10), blocked(vec![])); // the stale up is swallowed
    }

    #[test]
    fn out_of_range_profile_is_ignored() {
        let mut e = Engine::new(3, 0);
        assert_eq!(e.set_mode(Mode::Forward(3)), vec![]);
        assert_eq!(e.mode(), Mode::Local);
    }

    #[test]
    fn up_without_down_passes() {
        let mut e = fwd();
        assert_eq!(e.key(A, false, 0), pass());
        assert_eq!(e.key(VOLUP, false, 0), pass());
    }
}

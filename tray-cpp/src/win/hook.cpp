// The keyboard hook thread. It owns the routing Engine and is the single authority for the
// mode: the UI and the worker ask for mode changes with thread messages, and every change
// reaches the worker through the same channel as the key reports, in order.
//
// The hook callback does no I/O. It maps the key, asks the engine, queues the actions for the
// worker and returns, so Windows never removes the hook for being slow.
#include <future>

#include "../log.h"
#include "win.h"

namespace {

constexpr UINT WM_SET_MODE = WM_APP + 1, WM_TOGGLE = WM_APP + 2, WM_RELEASE = WM_APP + 3,
               WM_EXIT = WM_APP + 4;

// Lives on the hook thread only.
struct State {
    Engine engine;
    Chan<Msg>& tx;
    hook::Options opts;

    void dispatch(const Actions& actions) {
        for (auto& a : actions) {
            switch (a.kind) {
                case Action::SendReport: tx.send(Msg::keys(a.report)); break;
                case Action::SendConsumer: tx.send(Msg::media(a.usage)); break;
                case Action::ModeChanged: tx.send(Msg::mode(a.from, a.to)); break;
                case Action::ReleaseAll: tx.send({Msg::ReleaseAll}); break;
            }
        }
    }
};
State* g_state;

LRESULT CALLBACK hook_proc(int code, WPARAM wp, LPARAM lp) {
    auto& k = *reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
    // Injected input (ours, on-screen keyboards, remote tools) stays local unless testing.
    bool injected = k.flags & LLKHF_INJECTED;
    if (code == HC_ACTION &&
        (!injected || (g_state->opts.accept_injected && k.dwExtraInfo != sys::INJECT_MARK))) {
        bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        Key key = map_scancode(k.scanCode, k.flags & LLKHF_EXTENDED, k.vkCode);
        Verdict v = g_state->engine.key(key, down, k.time);
        if (g_state->opts.dump) {
            std::string acts;
            for (auto& a : v.actions) acts += std::format(" {}", int(a.kind));
            logln("key vk={:02X} scan={:03X} fl={:02X} {} {} -> block={} actions:{}", k.vkCode, k.scanCode,
                  k.flags, down ? "down" : "up  ", to_string(key), v.block, acts);
        }
        g_state->dispatch(v.actions);
        if (v.block && !g_state->opts.no_block) return 1;
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

}  // namespace

namespace hook {

void Ref::set_mode(Mode m) const { PostThreadMessageW(tid, WM_SET_MODE, WPARAM(m.profile + 1), 0); }
void Ref::toggle() const { PostThreadMessageW(tid, WM_TOGGLE, 0, 0); }
void Ref::release() const { PostThreadMessageW(tid, WM_RELEASE, 0, 0); }
void Ref::exit() const { PostThreadMessageW(tid, WM_EXIT, 0, 0); }

Ref spawn(Chan<Msg>& tx, uint8_t last, Options opts, std::thread& thread) {
    std::promise<DWORD> ready;
    auto tid = ready.get_future();
    thread = std::thread([&tx, last, opts, &ready] {
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);  // create the queue before anyone posts to it
        State st{Engine(3, last), tx, opts};
        g_state = &st;
        HHOOK h = SetWindowsHookExW(WH_KEYBOARD_LL, hook_proc, GetModuleHandleW(nullptr), 0);
        if (!h) {
            ready.set_exception(std::make_exception_ptr(
                std::runtime_error(std::format("SetWindowsHookEx failed: error {}", GetLastError()))));
            return;
        }
        ready.set_value(GetCurrentThreadId());
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            switch (msg.message) {
                case WM_SET_MODE:
                    st.dispatch(st.engine.set_mode(msg.wParam ? Mode::forward(uint8_t(msg.wParam - 1))
                                                              : Mode::local()));
                    break;
                case WM_TOGGLE: st.dispatch(st.engine.toggle()); break;
                case WM_RELEASE: st.dispatch(st.engine.release_remote()); break;
                case WM_EXIT:
                    st.dispatch(st.engine.set_mode(Mode::local()));
                    tx.send({Msg::Quit});
                    UnhookWindowsHookEx(h);
                    logln("hook removed");
                    return;
            }
        }
    });
    return {tid.get()};
}

}  // namespace hook

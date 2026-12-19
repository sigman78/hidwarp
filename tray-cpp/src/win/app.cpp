// Windows app: tray icon and menu, notifications, safety checks, thread wiring.
//
// Threads:
// * UI (this one): tray icon, menu, overlay, pairing dialog, session/desktop checks.
// * hook: the WH_KEYBOARD_LL hook and the routing engine (hook.cpp).
// * worker: the device connection (worker.cpp).
#include "win.h"

#include <shellapi.h>
#include <wtsapi32.h>

#include <cstdio>
#include <map>

#include "../log.h"

namespace {

constexpr UINT WM_TRAY = WM_APP + 10, WM_UI = WM_APP + 11;
constexpr UINT_PTR TIMER_POLL = 1, TIMER_FLASH = 2;
enum : UINT {
    CMD_LOCAL = 100,
    CMD_FORWARD = 101,  // +profile
    CMD_PAIR = 110,     // +profile
    CMD_UNPAIR = 120,   // +profile
    CMD_PAUSE = 130,
    CMD_AUTOSTART = 131,
    CMD_LOG = 132,
    CMD_KEEP_BANNER = 133,
    CMD_EXIT = 199,
};
constexpr const char* USAGE =
    "hidwarp-tray [--port COMx|auto] [--no-block] [--dump] [--exit]\n\n"
    "  --port COMx   use this port and remember it; \"auto\" forgets it and probes\n"
    "                every ESP32 USB Serial/JTAG port (also: HIDWARP_PORT)\n"
    "  --no-block    never swallow keys: they reach Windows and the host (testing)\n"
    "  --dump        log every key event with its mapping (implies --no-block)\n"
    "  --exit        close the running instance";

struct Args {
    std::optional<std::string> port;
    bool no_block = false, dump = false, accept_injected = false, exit = false;
};

// Throws with the message to show on bad arguments or --help.
Args parse_args() {
    Args a;
    int argc;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        std::string s = sys::utf8(argv[i]);
        if (s == "--port" || s == "-p") {
            // remembered for later starts (e.g. "Start with Windows"); "auto" forgets it
            std::string v = i + 1 < argc ? sys::utf8(argv[++i]) : "";
            bool forget = !_stricmp(v.c_str(), "auto");
            sys::set_setting_string(L"Port", forget ? "" : v);
            if (!forget) a.port = v;
        } else if (s == "--no-block") {
            a.no_block = true;
        } else if (s == "--dump") {
            a.dump = a.no_block = true;
        } else if (s == "--accept-injected") {  // test aid: synthetic keys drive the engine
            a.accept_injected = true;
        } else if (s == "--exit") {
            a.exit = true;
        } else if (s == "-h" || s == "--help") {
            throw std::runtime_error(USAGE);
        } else {
            throw std::runtime_error(std::format("unknown argument \"{}\" (try --help)", s));
        }
    }
    LocalFree(argv);
    char env[64];
    if (!a.port && GetEnvironmentVariableA("HIDWARP_PORT", env, sizeof env)) a.port = env;
    if (!a.port && !sys::setting_string(L"Port").empty()) a.port = sys::setting_string(L"Port");
    return a;
}

// ------------------------------------------------------------------ worker host

// The worker's view of the platform.
struct WinHost : Host {
    hook::Ref hook;
    Chan<UiEvent>& ui_tx;
    HWND hwnd;

    WinHost(hook::Ref h, Chan<UiEvent>& c, HWND w) : hook(h), ui_tx(c), hwnd(w) {}
    void force_mode(Mode m) override { hook.set_mode(m); }
    void ui(UiEvent ev) override {
        ui_tx.send(std::move(ev));
        PostMessageW(hwnd, WM_UI, 0, 0);
    }
    bool caps_lock() override { return sys::caps_lock(); }
    void set_caps_lock(bool on) override {
        logln("caps lock -> {}", on);
        sys::set_caps_lock(on);
    }
};

// ------------------------------------------------------------------ app state

std::string profile_text(const Status& st, size_t p) {
    if (p >= st.profiles.size() || !st.profiles[p].bonded) return "not paired";
    auto& pr = st.profiles[p];
    return pr.label.empty() ? "host " + pr.peer.str(false) : pr.label;
}

const char* link_text(uint8_t l) {
    static const char* t[] = {"idle",     "waiting for host", "pairing",  "connecting",
                              "securing", "connected",        "switching"};
    return l < std::size(t) ? t[l] : "?";
}

struct App {
    HWND hwnd = nullptr, overlay = nullptr;
    hook::Ref hook;
    Chan<Msg> tx;
    Chan<UiEvent> ui_rx;
    std::optional<Snapshot> snap;
    std::map<int, HICON> icons;
    int icon_size = 16;
    std::optional<Look> look;
    std::string tip;
    UINT taskbar_created = 0;
    bool self_elevated = false, no_block = false;
    bool secure = false, elevated_fg = false;  // last safety-check results (act on transitions)
    Mode shown_mode;
    bool flashing = false;
    bool keep_banner = false;  // setting: while forwarding, show the banner all the time, not the pill

    NOTIFYICONDATAW nid() const { return {.cbSize = sizeof(NOTIFYICONDATAW), .hWnd = hwnd, .uID = 1}; }

    HICON icon(Look l) {
        auto& h = icons[l.id()];
        if (!h) h = sys::make_icon(render_icon(l, icon_size));
        return h;
    }

    void add_tray_icon() {
        auto n = nid();
        n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        n.uCallbackMessage = WM_TRAY;
        n.hIcon = icon(look.value_or(Look{Look::Offline}));
        sys::copy_wide(n.szTip, tip.empty() ? "HIDWarp" : tip);
        Shell_NotifyIconW(NIM_ADD, &n);
        n.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &n);
    }

    void remove_tray_icon() {
        auto n = nid();
        Shell_NotifyIconW(NIM_DELETE, &n);
        for (auto& [_, h] : icons) DestroyIcon(h);
        icons.clear();
    }

    void balloon(const std::string& title, const std::string& text, bool warn) const {
        auto n = nid();
        n.uFlags = NIF_INFO;
        sys::copy_wide(n.szInfoTitle, title);
        sys::copy_wide(n.szInfo, text);
        n.dwInfoFlags = (warn ? NIIF_WARNING : NIIF_INFO) | NIIF_NOSOUND;
        Shell_NotifyIconW(NIM_MODIFY, &n);
    }

    Mode mode() const { return snap ? snap->mode : Mode::local(); }
    bool connected() const { return snap && snap->conn.state == Conn::Connected; }
    const Status* status() const { return snap && snap->status ? &*snap->status : nullptr; }
    std::string device_name() const { return connected() ? snap->conn.name : "HIDWarp"; }

    // Where keys go, e.g. "Host 2 (laptop)".
    std::string target_text(uint8_t p) const {
        auto st = status();
        if (st && p < st->profiles.size() && !st->profiles[p].label.empty())
            return std::format("Host {} ({})", p + 1, st->profiles[p].label);
        return std::format("Host {}", p + 1);
    }

    Rgb overlay_color(Mode m, bool strong) const {
        if (!m.forwarding()) return {0x50, 0x55, 0x5C};
        return strong ? profile_color(uint8_t(m.profile)) : Rgb{0x6A, 0x6F, 0x76};
    }

    // Recomputes icon, tooltip and overlay from the latest snapshot.
    void refresh() {
        Mode m = mode();
        bool ready = snap && snap->target_ready, caps = status() && status()->leds & 2;
        Look l = !connected()     ? Look{Look::Offline}
                 : m.forwarding() ? Look{Look::Forward, uint8_t(m.profile), ready}
                                  : Look{Look::Local};
        std::string t;
        if (snap && snap->conn.state == Conn::Paused)
            t = "HIDWarp: port released for other tools";
        else if (!connected())
            t = "HIDWarp: device not connected";
        else if (!m.forwarding())
            t = "HIDWarp: keys stay on Windows";
        else
            t = std::format("HIDWarp: typing on {}{}{}", target_text(uint8_t(m.profile)),
                            ready ? "" : " (connecting…)", ready && caps ? ", Caps Lock on" : "");
        if (no_block) t += " [test mode]";
        if (l != look || t != tip) {
            look = l, tip = t;
            auto n = nid();
            n.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
            n.hIcon = icon(l);
            sys::copy_wide(n.szTip, t);
            Shell_NotifyIconW(NIM_MODIFY, &n);
        }

        // overlay: a banner on every switch, then the pill (or the banner, if it is set to
        // stay) while forwarding
        if (m != shown_mode) {
            shown_mode = m;
            if (m.forwarding()) sys::set_setting_u32(L"LastProfile", m.profile);
            overlay::show(
                overlay,
                m.forwarding() ? "Typing on " + target_text(uint8_t(m.profile)) : "Keys stay on Windows",
                overlay_color(m, true), true);
            flashing = true;
            SetTimer(hwnd, TIMER_FLASH, 1150, nullptr);
            return;
        }
        if (flashing) return;
        if (!m.forwarding()) return overlay::hide(overlay);
        const char* to = keep_banner ? "Typing on" : "→";
        std::string text =
            elevated_fg ? "Admin window has focus: keys stay here"
            : !ready    ? std::format("{} {} · connecting…", to, target_text(uint8_t(m.profile)))
                        : std::format("{} {}{}", to, target_text(uint8_t(m.profile)), caps ? " · CAPS" : "");
        overlay::show(overlay, text, overlay_color(m, ready && !elevated_fg), keep_banner);
    }

    void drain_ui() {
        while (auto ev = ui_rx.try_recv()) {
            switch (ev->kind) {
                case UiEvent::State: snap = std::move(ev->snap); break;
                case UiEvent::Notify: balloon(ev->title, ev->text, ev->warn); break;
                case UiEvent::Pair: pair_dialog::on_event(ev->pair); break;
            }
        }
        refresh();
    }

    // Safety checks while forwarding (every 200 ms).
    void poll() {
        if (!mode().forwarding()) {
            secure = elevated_fg = false;
            return;
        }
        // Ctrl+Alt+Del, UAC prompt: the hook is blind there, held keys would stick
        bool s = sys::secure_desktop_active();
        if (s && !secure) {
            logln("secure desktop: releasing host keys");
            hook.release();
        }
        secure = s;
        // an elevated window has focus: a non-elevated hook does not see its keys
        bool el = !self_elevated && !s && sys::foreground_elevated();
        if (el != elevated_fg) {
            elevated_fg = el;
            if (el) {
                logln("elevated foreground window: forwarding paused");
                hook.release();
            }
            refresh();
        }
    }

    HMENU build_menu() const {
        auto st = status();
        Mode m = mode();
        HMENU menu = CreatePopupMenu(), pairm = CreatePopupMenu(), unpairm = CreatePopupMenu();
        auto add = [](HMENU h, UINT flags, UINT_PTR id, const std::string& text) {
            AppendMenuW(h, flags, id, sys::wide(text).c_str());
        };
        std::string header =
            !snap                              ? "Starting…"
            : snap->conn.state == Conn::Paused ? "Port released for other tools"
            : snap->conn.state == Conn::Connected
                ? std::format("{} on {} (fw {})", snap->conn.name, snap->conn.port, snap->conn.fw)
                : "Device not connected (details in the log)";
        add(menu, MF_STRING | MF_GRAYED, 0, header);
        add(menu, MF_SEPARATOR, 0, "");
        add(menu, MF_STRING | (m.forwarding() ? 0 : MF_CHECKED), CMD_LOCAL, "Keys stay on Windows\tRCtrl+0");
        bool any_bonded = false;
        for (uint8_t p = 0; p < 3; p++) {
            bool usable = st && p < st->profiles.size() && st->profiles[p].bonded;
            std::string text = std::format("&{}  {}", p + 1, st ? profile_text(*st, p) : "-");
            if (usable && st->active == p) text += std::format(" ({})", link_text(st->link));
            add(menu,
                MF_STRING | (m == Mode::forward(p) ? MF_CHECKED : 0) |
                    (usable && connected() ? 0 : MF_GRAYED),
                CMD_FORWARD + p, text + std::format("\tRCtrl+{}", p + 1));
            auto name = std::format("Profile &{} ({})…", p + 1, st ? profile_text(*st, p) : "");
            add(pairm, MF_STRING, CMD_PAIR + p, name);
            if (usable) add(unpairm, MF_STRING, CMD_UNPAIR + p, name), any_bonded = true;
        }
        add(menu, MF_SEPARATOR, 0, "");
        add(menu, MF_POPUP | (connected() ? 0 : MF_GRAYED), UINT_PTR(pairm), "&Pair a host");
        add(menu, MF_POPUP | (connected() && any_bonded ? 0 : MF_GRAYED), UINT_PTR(unpairm), "&Unpair");
        add(menu, MF_SEPARATOR, 0, "");
        bool paused = snap && snap->conn.state == Conn::Paused;
        add(menu, MF_STRING | (paused ? MF_CHECKED : 0), CMD_PAUSE, "&Release port for the CLI");
        add(menu, MF_STRING | (sys::autostart() ? MF_CHECKED : 0), CMD_AUTOSTART, "Start with &Windows");
        add(menu, MF_STRING | (keep_banner ? MF_CHECKED : 0), CMD_KEEP_BANNER,
            "&Keep banner while forwarding");
        add(menu, MF_STRING, CMD_LOG, "Open &log");
        add(menu, MF_SEPARATOR, 0, "");
        add(menu, MF_STRING, CMD_EXIT, "E&xit");
        return menu;
    }
};

App g_app;

// Begins an orderly exit (menu, logoff): the hook goes local and tells the worker to quit;
// the worker releases keys on the device and restores Caps Lock.
void shutdown() {
    g_app.remove_tray_icon();
    overlay::hide(g_app.overlay);
    g_app.hook.exit();
    KillTimer(g_app.hwnd, TIMER_POLL);
    DestroyWindow(g_app.hwnd);
}

void run_command(UINT cmd) {
    auto& a = g_app;
    if (cmd == CMD_LOCAL) {
        a.hook.set_mode(Mode::local());
    } else if (cmd >= CMD_FORWARD && cmd < CMD_FORWARD + 3) {
        a.hook.set_mode(Mode::forward(uint8_t(cmd - CMD_FORWARD)));
    } else if (cmd >= CMD_PAIR && cmd < CMD_PAIR + 3) {
        auto p = uint8_t(cmd - CMD_PAIR);
        auto st = a.status();
        bool bonded = st && p < st->profiles.size() && st->profiles[p].bonded;
        pair_dialog::open(p, bonded ? std::optional(profile_text(*st, p)) : std::nullopt,
                          st && p < st->profiles.size() ? st->profiles[p].label : "", a.device_name(), a.tx);
    } else if (cmd >= CMD_UNPAIR && cmd < CMD_UNPAIR + 3) {
        auto p = uint8_t(cmd - CMD_UNPAIR);
        auto q = std::format(
            "Forget the host on profile {} ({})?\n\nIt can no longer connect until it is paired "
            "again. Also remove \"HIDWarp\" from its Bluetooth settings.",
            p + 1, a.status() ? profile_text(*a.status(), p) : "");
        if (sys::message_box(q, MB_YESNO | MB_ICONWARNING) == IDYES) a.tx.send(Msg::unpair(p));
    } else if (cmd == CMD_PAUSE) {
        a.tx.send(Msg::pause(!(a.snap && a.snap->conn.state == Conn::Paused)));
    } else if (cmd == CMD_AUTOSTART) {
        if (!sys::set_autostart(!sys::autostart()))
            sys::message_box("Could not change the Windows startup entry.", MB_OK | MB_ICONERROR);
    } else if (cmd == CMD_KEEP_BANNER) {
        a.keep_banner = !a.keep_banner;
        sys::set_setting_u32(L"KeepBanner", a.keep_banner);
        a.refresh();
    } else if (cmd == CMD_LOG) {
        ShellExecuteW(a.hwnd, L"open", sys::log_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (cmd == CMD_EXIT) {
        shutdown();
    }
}

void show_menu() {
    HMENU menu = g_app.build_menu();
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_app.hwnd);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y,
                                g_app.hwnd, nullptr);
    PostMessageW(g_app.hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    run_command(cmd);
}

LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_TRAY:
            if (LOWORD(lp) == WM_CONTEXTMENU) show_menu();
            if (LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT) g_app.hook.toggle();
            return 0;
        case WM_UI: g_app.drain_ui(); return 0;
        case WM_TIMER:
            if (wp == TIMER_POLL) g_app.poll();
            if (wp == TIMER_FLASH) {
                KillTimer(hwnd, TIMER_FLASH);
                g_app.flashing = false;
                g_app.refresh();
            }
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK || wp == WTS_CONSOLE_DISCONNECT || wp == WTS_REMOTE_DISCONNECT) {
                logln("session lock/disconnect ({}): going local", wp);
                g_app.hook.set_mode(Mode::local());
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMSUSPEND) {
                logln("suspend: going local");
                g_app.hook.set_mode(Mode::local());
            }
            return TRUE;
        case WM_CLOSE: shutdown(); return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
            if (wp) shutdown();
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    if (msg == g_app.taskbar_created && msg) {  // Explorer restarted: the tray icon is gone
        g_app.icons.clear();
        g_app.add_tray_icon();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND create_main_window() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = main_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"hidwarpTray";
    RegisterClassExW(&wc);
    // a hidden top-level window (not message-only: it must get TaskbarCreated)
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, wc.lpszClassName, 0, 0, 0, 0, 0, nullptr, nullptr,
                                wc.hInstance, nullptr);
    if (!hwnd) throw std::runtime_error(std::format("CreateWindowEx failed: error {}", GetLastError()));
    return hwnd;
}

void run() {
    Args args;
    try {
        args = parse_args();
    } catch (const std::exception& e) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) std::fprintf(stderr, "%s\n", e.what());
        sys::message_box(e.what(), MB_OK);
        return;
    }
    if (args.exit) {
        if (HWND w = FindWindowW(L"hidwarpTray", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
        return;
    }
    FILE* con;
    if (args.dump && AttachConsole(ATTACH_PARENT_PROCESS)) freopen_s(&con, "CONOUT$", "w", stderr);
    log_init(sys::log_path(), args.dump);
    logln("---- hidwarp-tray (C++) starting (no_block={})", args.no_block);

    CreateMutexW(nullptr, FALSE, L"Local\\hidwarp-tray-single-instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
        throw std::runtime_error("hidwarp-tray is already running (see the tray).");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);

    auto& a = g_app;
    a.hwnd = create_main_window();
    a.overlay = overlay::create();
    std::thread hook_thread;
    auto last = uint8_t(std::min(sys::setting_u32(L"LastProfile").value_or(0), 2u));
    a.hook = hook::spawn(a.tx, last, {args.no_block, args.dump, args.accept_injected}, hook_thread);
    WinHost host(a.hook, a.ui_rx, a.hwnd);
    Worker worker(host, a.tx, serial::opener(args.port));
    std::thread worker_thread([&] { worker.run(); });

    a.icon_size = std::max(GetSystemMetrics(SM_CXSMICON), 16);
    a.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    a.self_elevated = sys::self_elevated();
    a.no_block = args.no_block;
    a.keep_banner = sys::setting_u32(L"KeepBanner").value_or(0) != 0;
    a.add_tray_icon();
    a.refresh();
    WTSRegisterSessionNotification(a.hwnd, NOTIFY_FOR_THIS_SESSION);
    SetTimer(a.hwnd, TIMER_POLL, 200, nullptr);
    if (args.no_block)
        a.balloon("HIDWarp: test mode", "Keys are never blocked: they reach Windows and the host.", false);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (pair_dialog::hwnd() && IsDialogMessageW(pair_dialog::hwnd(), &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    hook_thread.join();
    worker_thread.join();
    logln("exit");
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    try {
        run();
    } catch (const std::exception& e) {
        logln("fatal: {}", e.what());
        sys::message_box(e.what(), MB_OK | MB_ICONERROR);
    }
    return 0;
}

// The pairing dialog: label, countdown, passkey entry, result. Replaces `hidwarp pair`.
#include <algorithm>
#include <chrono>

#include "win.h"

namespace {

constexpr int ID_TEXT = 200, ID_LABEL = 202, ID_PASS = 204;
constexpr UINT_PTR TIMER_TICK = 1, TIMER_CLOSE = 2;
constexpr uint16_t PAIR_SECS = 90;

struct Dialog {
    enum class Stage { Setup, Waiting, Passkey, Done };
    HWND hwnd = nullptr;
    uint8_t profile = 0;
    std::string device_name;
    Chan<Msg>* tx = nullptr;
    Stage stage = Stage::Setup;
    std::chrono::steady_clock::time_point deadline;
    std::string host;
    HFONT font = nullptr;

    HWND item(int id) const { return GetDlgItem(hwnd, id); }
    void set_text(int id, const std::string& s) const { SetWindowTextW(item(id), sys::wide(s).c_str()); }
    std::string get_text(int id) const {
        wchar_t buf[64];
        return sys::utf8({buf, size_t(GetWindowTextW(item(id), buf, 64))});
    }
    void enable(int id, bool on) const { EnableWindow(item(id), on); }

    void refresh() const {
        auto left =
            std::chrono::ceil<std::chrono::seconds>(deadline - std::chrono::steady_clock::now()).count();
        if (stage == Stage::Waiting) {
            auto t = std::format("On the host, open the Bluetooth settings and add \"{}\".", device_name);
            if (!host.empty()) t += std::format("\nHost {} connected, securing the link…", host);
            set_text(ID_TEXT, t + std::format("\nThe pairing window closes in {} s.", std::max(left, 0LL)));
        } else if (stage == Stage::Passkey) {
            set_text(ID_TEXT, std::format("The host shows a 6-digit passkey. Type it below and press Enter.\n"
                                          "The pairing window closes in {} s.",
                                          std::max(left, 0LL)));
        }
    }

    // OK / Enter.
    void ok() {
        if (stage == Stage::Setup) {
            auto label = get_text(ID_LABEL);
            label.erase(0, label.find_first_not_of(' '));
            label.erase(label.find_last_not_of(' ') + 1);
            tx->send(Msg::pair(profile, PAIR_SECS, label));
            enable(ID_LABEL, false);
            enable(IDOK, false);
            set_text(ID_TEXT, "Opening the pairing window…");
        } else if (stage == Stage::Passkey) {
            auto code = get_text(ID_PASS);
            if (code.size() != 6 || !std::ranges::all_of(code, [](char c) { return c >= '0' && c <= '9'; })) {
                set_text(ID_TEXT, "The passkey has 6 digits. Type it below and press Enter.");
                return;
            }
            tx->send(Msg::pass(uint32_t(std::stoul(code))));
            enable(ID_PASS, false);
            enable(IDOK, false);
            set_text(ID_TEXT, "Passkey sent. Waiting for the host…");
        }
    }

    // Cancel / Esc / close box: stop pairing if it is running.
    void cancel() const {
        if (stage == Stage::Passkey) tx->send(Msg::pass(std::nullopt));
        if (stage == Stage::Passkey || stage == Stage::Waiting) tx->send({Msg::PairCancel});
    }
} g_dlg;

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_COMMAND:
            if (HIWORD(wp) != 0) break;  // button click, or IDOK/IDCANCEL from Enter/Esc
            if (LOWORD(wp) == IDOK) g_dlg.ok();
            if (LOWORD(wp) != IDCANCEL) return 0;
            g_dlg.cancel();
            DestroyWindow(hwnd);
            return 0;
        case WM_TIMER:
            if (wp == TIMER_CLOSE)
                DestroyWindow(hwnd);
            else
                g_dlg.refresh();
            return 0;
        case WM_CLOSE:
            g_dlg.cancel();
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            DeleteObject(g_dlg.font);
            g_dlg = {};
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

namespace pair_dialog {

HWND hwnd() { return g_dlg.hwnd; }

void open(uint8_t profile, std::optional<std::string> replaces, const std::string& label,
          const std::string& device_name, Chan<Msg>& tx) {
    if (g_dlg.hwnd) {
        SetForegroundWindow(g_dlg.hwnd);
        return;
    }
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"hidwarpPair";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, ex = WS_EX_CONTROLPARENT | WS_EX_TOPMOST;
    RECT rc{0, 0, sys::dpi(420), sys::dpi(200)};
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    auto title = sys::wide(std::format("HIDWarp: pair profile {}", profile + 1));
    HWND hwnd = CreateWindowExW(
        ex, wc.lpszClassName, title.c_str(), style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
        (GetSystemMetrics(SM_CYSCREEN) - h) / 3, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    g_dlg = {hwnd, profile, device_name, &tx};
    g_dlg.font = sys::font(12, FW_NORMAL);
    auto child = [&](const wchar_t* cls, const std::string& text, DWORD st, DWORD exs, int id, int x, int y,
                     int cw, int ch) {
        HWND c = CreateWindowExW(exs, cls, sys::wide(text).c_str(), WS_CHILD | WS_VISIBLE | st, sys::dpi(x),
                                 sys::dpi(y), sys::dpi(cw), sys::dpi(ch), hwnd, HMENU(INT_PTR(id)),
                                 wc.hInstance, nullptr);
        SendMessageW(c, WM_SETFONT, WPARAM(g_dlg.font), TRUE);
        return c;
    };
    auto intro = std::format("Pair a new host on profile {}.", profile + 1);
    if (replaces) intro += std::format(" This replaces {}.", *replaces);
    intro += "\nEnter a name for it if you like, then click Start.";
    child(L"STATIC", intro, 0, 0, ID_TEXT, 14, 12, 392, 64);
    child(L"STATIC", "Name for this host:", 0, 0, 201, 14, 90, 150, 20);
    HWND le = child(L"EDIT", label, WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, ID_LABEL, 170,
                    86, 236, 24);
    SendMessageW(le, EM_LIMITTEXT, KBD_LABEL_MAX, 0);
    child(L"STATIC", "Passkey shown on the host:", 0, 0, 203, 14, 122, 150, 20);
    HWND pe =
        child(L"EDIT", "", WS_TABSTOP | WS_BORDER | ES_NUMBER, WS_EX_CLIENTEDGE, ID_PASS, 170, 118, 100, 24);
    SendMessageW(pe, EM_LIMITTEXT, 6, 0);
    EnableWindow(pe, FALSE);
    child(L"BUTTON", "Start", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, IDOK, 220, 160, 90, 28);
    child(L"BUTTON", "Cancel", WS_TABSTOP | BS_PUSHBUTTON, 0, IDCANCEL, 316, 160, 90, 28);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(le);
}

void on_event(const PairEvent& ev) {
    auto& d = g_dlg;
    if (!d.hwnd) return;
    using Stage = Dialog::Stage;
    switch (ev.kind) {
        case PairEvent::Opened:
            d.stage = Stage::Waiting;
            d.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(ev.secs);
            SetTimer(d.hwnd, TIMER_TICK, 500, nullptr);
            d.refresh();
            break;
        case PairEvent::HostConnected:
            if (d.stage != Stage::Waiting) break;
            d.host = ev.host.str();
            d.refresh();
            break;
        case PairEvent::PasskeyRequest:
            if (d.stage != Stage::Waiting && d.stage != Stage::Passkey) break;
            d.stage = Stage::Passkey;
            d.refresh();
            d.enable(ID_PASS, true);
            d.enable(IDOK, true);
            d.set_text(IDOK, "Send");
            SetForegroundWindow(d.hwnd);
            SetFocus(d.item(ID_PASS));
            break;
        case PairEvent::Done:
            if (d.stage == Stage::Setup) {  // e.g. the device refused to open the window
                d.set_text(ID_TEXT, ev.text);
                break;
            }
            d.stage = Stage::Done;
            KillTimer(d.hwnd, TIMER_TICK);
            d.enable(ID_PASS, false);
            ShowWindow(d.item(IDOK), SW_HIDE);
            d.set_text(IDCANCEL, "Close");
            if (ev.ok) {
                d.set_text(
                    ID_TEXT,
                    std::format("{}\nThe host reconnects on its own from now on. Tap Right Ctrl, or press "
                                "Right Ctrl+{}, to type on it.",
                                ev.text, d.profile + 1));
                SetTimer(d.hwnd, TIMER_CLOSE, 6000, nullptr);
            } else {
                d.set_text(ID_TEXT,
                           std::format("{}\nRemove \"{}\" from the host's Bluetooth list and try again.",
                                       ev.text, d.device_name));
            }
            break;
    }
}

}  // namespace pair_dialog

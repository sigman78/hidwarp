// The Windows modules of the app (app.cpp wires them together).
#pragma once
#include <windows.h>

#include <cwchar>
#include <filesystem>
#include <thread>

#include "../icon.h"
#include "../worker.h"

namespace sys {  // sys.cpp: strings, registry, Caps Lock, desktop and elevation checks, icons

// dwExtraInfo marker on input this app injects (the hook passes all injected input anyway).
constexpr ULONG_PTR INJECT_MARK = 0x626C6B62;  // "blkb"

std::wstring wide(std::string_view s);
std::string utf8(std::wstring_view s);
template <size_t N>
void copy_wide(wchar_t (&dst)[N], std::string_view s) {  // truncated, NUL-terminated
    wcsncpy_s(dst, wide(s).c_str(), _TRUNCATE);
}
int message_box(const std::string& text, UINT flags);

std::optional<uint32_t> setting_u32(const wchar_t* name);  // HKCU\Software\hidwarp\tray
void set_setting_u32(const wchar_t* name, uint32_t v);
std::string setting_string(const wchar_t* name);
void set_setting_string(const wchar_t* name, const std::string& v);
bool autostart();  // "Start with Windows" points at this executable
bool set_autostart(bool on);
std::filesystem::path log_path();

bool caps_lock();
void set_caps_lock(bool on);  // toggles Windows' Caps Lock (and with it the keyboard LED)
// True when the input desktop is not ours: Ctrl+Alt+Del screen, UAC prompt, lock screen.
// The hook sees no keys there, so key-ups of held keys never arrive.
bool secure_desktop_active();
bool self_elevated();
// True when the foreground window belongs to an elevated process. A non-elevated hook does
// not see keys typed into such a window (UIPI).
bool foreground_elevated();
HICON make_icon(const Canvas& c);
int dpi(int v);  // scales 96-dpi pixels to the system DPI
HFONT font(int px, int weight);

}  // namespace sys

namespace serial {  // serial.cpp: the COM port and finding the device

// The configured port, or every port that looks like an ESP32 USB Serial/JTAG (303A:1001),
// probed with HELLO (so a second Espressif board doesn't block us).
Opener opener(std::optional<std::string> port);

}  // namespace serial

namespace hook {  // hook.cpp: the WH_KEYBOARD_LL hook thread, owner of the routing engine

struct Options {
    bool no_block = false;         // never swallow keys (they reach Windows *and* the host)
    bool dump = false;             // log every key event with its mapping and verdict
    bool accept_injected = false;  // test aid: injected input (except ours) counts as physical
};

// Handle to the running hook thread; every call is cheap and allowed from any thread.
struct Ref {
    DWORD tid = 0;
    void set_mode(Mode m) const;
    void toggle() const;
    void release() const;  // drop the keys held on the host (their key-ups will not arrive)
    void exit() const;     // go local, tell the worker to quit, unhook and end the thread
};

Ref spawn(Chan<Msg>& tx, uint8_t last, Options opts, std::thread& thread);

}  // namespace hook

namespace overlay {  // overlay.cpp: always-on-top, click-through indicator

HWND create();
// Shows `text` on a `bg` background: as a large banner (`big`) or the small pill.
void show(HWND hwnd, const std::string& text, Rgb bg, bool big);
void hide(HWND hwnd);

}  // namespace overlay

namespace pair_dialog {  // pair.cpp: label, countdown, passkey entry, result

// Opens the dialog for `profile` (or brings the open one forward).
void open(uint8_t profile, std::optional<std::string> replaces, const std::string& label,
          const std::string& device_name, Chan<Msg>& tx);
void on_event(const PairEvent& ev);  // ignored when the dialog is closed
HWND hwnd();                         // the open dialog, for IsDialogMessage

}  // namespace pair_dialog

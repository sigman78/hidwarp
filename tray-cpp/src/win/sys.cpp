#include "win.h"

static const wchar_t* SETTINGS_KEY = L"Software\\hidwarp\\tray";
static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* RUN_VALUE = L"hidwarp-tray";

namespace sys {

std::wstring wide(std::string_view s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    return w;
}

std::string utf8(std::wstring_view w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}

int message_box(const std::string& text, UINT flags) {
    return MessageBoxW(nullptr, wide(text).c_str(), L"HIDWarp", flags);
}

// ------------------------------------------------------------------ registry (HKCU)

static std::optional<std::wstring> reg_get_string(const wchar_t* key, const wchar_t* value) {
    wchar_t buf[1024];
    DWORD len = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, nullptr, buf, &len)) return std::nullopt;
    return std::wstring(buf);
}

static bool reg_set_string(const wchar_t* key, const wchar_t* value, const std::wstring& data) {
    return !RegSetKeyValueW(HKEY_CURRENT_USER, key, value, REG_SZ, data.c_str(),
                            DWORD((data.size() + 1) * 2));
}

std::optional<uint32_t> setting_u32(const wchar_t* name) {
    DWORD v, len = 4;
    if (RegGetValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, RRF_RT_REG_DWORD, nullptr, &v, &len))
        return std::nullopt;
    return v;
}

void set_setting_u32(const wchar_t* name, uint32_t v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, SETTINGS_KEY, name, REG_DWORD, &v, 4);
}

std::string setting_string(const wchar_t* name) {
    return utf8(reg_get_string(SETTINGS_KEY, name).value_or(L""));
}

void set_setting_string(const wchar_t* name, const std::string& v) {
    reg_set_string(SETTINGS_KEY, name, wide(v));
}

static std::wstring run_command() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return L"\"" + std::wstring(buf) + L"\"";
}

bool autostart() {
    auto v = reg_get_string(RUN_KEY, RUN_VALUE);
    return v && !_wcsicmp(v->c_str(), run_command().c_str());
}

bool set_autostart(bool on) {
    if (on) return reg_set_string(RUN_KEY, RUN_VALUE, run_command());
    RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE);
    return true;
}

std::filesystem::path log_path() {
    wchar_t buf[MAX_PATH];
    std::filesystem::path base = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)
                                     ? std::filesystem::path(buf)
                                     : std::filesystem::temp_directory_path();
    return base / "hidwarp" / "tray.log";
}

// ------------------------------------------------------------------ keyboard

bool caps_lock() { return GetKeyState(VK_CAPITAL) & 1; }

void set_caps_lock(bool on) {
    if (caps_lock() == on) return;
    INPUT in[2] = {};
    for (int i = 0; i < 2; i++) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki = {VK_CAPITAL, 0x3A, DWORD(i ? KEYEVENTF_KEYUP : 0), 0, INJECT_MARK};
    }
    SendInput(2, in, sizeof(INPUT));
}

// ------------------------------------------------------------------ desktop, elevation

bool secure_desktop_active() {
    HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
    if (!d) return true;
    CloseDesktop(d);
    return false;
}

static bool token_elevated(HANDLE process) {
    HANDLE tok;
    if (!OpenProcessToken(process, TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION el{};
    DWORD len;
    bool ok = GetTokenInformation(tok, TokenElevation, &el, sizeof el, &len);
    CloseHandle(tok);
    return ok && el.TokenIsElevated;
}

bool self_elevated() { return token_elevated(GetCurrentProcess()); }

bool foreground_elevated() {
    DWORD pid = 0;
    if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    bool r = token_elevated(h);
    CloseHandle(h);
    return r;
}

// ------------------------------------------------------------------ icons, fonts

HICON make_icon(const Canvas& c) {
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), c.size, -c.size /* top-down */, 1, 32, BI_RGB}};
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color || !bits) return nullptr;
    auto dst = static_cast<uint8_t*>(bits);
    for (size_t i = 0; i < c.px.size(); i += 4) {  // RGBA -> BGRA
        dst[i] = c.px[i + 2], dst[i + 1] = c.px[i + 1], dst[i + 2] = c.px[i], dst[i + 3] = c.px[i + 3];
    }
    HBITMAP mask = CreateBitmap(c.size, c.size, 1, 1, nullptr);
    ICONINFO info{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

int dpi(int v) { return MulDiv(v, GetDpiForSystem(), 96); }

HFONT font(int px, int weight) {
    return CreateFontW(-dpi(px), 0, 0, 0, weight, 0, 0, 0, 0, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

}  // namespace sys

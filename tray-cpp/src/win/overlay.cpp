// While forwarding, a small pill at the top of the active monitor says where the keys go. On
// every switch it briefly shows a large banner in the lower part of the screen,
// which can be set to stay in place of the pill.
#include "win.h"

namespace {

struct Overlay {
    std::wstring text;
    COLORREF bg = 0;
    bool big = false;
    HFONT font_big = nullptr, font_small = nullptr;
} g_ov;

LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_PAINT) return DefWindowProcW(hwnd, msg, wp, lp);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    HBRUSH br = CreateSolidBrush(g_ov.bg);
    FillRect(dc, &rc, br);
    DeleteObject(br);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    auto old = SelectObject(dc, g_ov.big ? g_ov.font_big : g_ov.font_small);
    DrawTextW(dc, g_ov.text.c_str(), -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
    return 0;
}

}  // namespace

namespace overlay {

HWND create() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"hidwarpOverlay";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, wc.lpszClassName, WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(hwnd, 0, 225, LWA_ALPHA);
    g_ov.font_big = sys::font(26, FW_SEMIBOLD);
    g_ov.font_small = sys::font(13, FW_SEMIBOLD);
    return hwnd;
}

void show(HWND hwnd, const std::string& text, Rgb bg, bool big) {
    g_ov.text = sys::wide(text);
    g_ov.bg = RGB(bg[0], bg[1], bg[2]);
    g_ov.big = big;
    // measure the text
    HDC dc = GetDC(hwnd);
    auto old = SelectObject(dc, big ? g_ov.font_big : g_ov.font_small);
    SIZE sz;
    GetTextExtentPoint32W(dc, g_ov.text.c_str(), int(g_ov.text.size()), &sz);
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    int w = sz.cx + 2 * sys::dpi(big ? 28 : 12), h = sz.cy + sys::dpi(big ? 24 : 8);

    // centred on the monitor the user is looking at
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT wa = mi.rcWork;
    int x = wa.left + (wa.right - wa.left - w) / 2;
    // banner: centred 1/6 of the work-area height above the bottom edge; pill: at the top
    int y = big ? wa.bottom - (wa.bottom - wa.top) / 6 - h / 2 : wa.top + sys::dpi(6);
    int r = big ? sys::dpi(16) : h;
    SetWindowRgn(hwnd, CreateRoundRectRgn(0, 0, w + 1, h + 1, r, r), FALSE);
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    InvalidateRect(hwnd, nullptr, TRUE);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
}

void hide(HWND hwnd) { ShowWindow(hwnd, SW_HIDE); }

}  // namespace overlay

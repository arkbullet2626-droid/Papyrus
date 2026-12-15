// Papyrus "Clip saved" pop-up.
// A small card in the top-right corner of the recorded monitor that shows for about 2.5 seconds after a save.
// It never takes focus, lets every click through to the game, and is excluded from screen capture, so it can never
// end up inside a later clip. If Windows cannot exclude it from capture, it is not shown at all (the caller beeps).
// Everything here runs on the save thread, which pumps messages between saves.
#pragma once
#include <windows.h>
#include <dwmapi.h>
#include <cwchar>

namespace note {

static HWND    s_wnd = nullptr;
static bool    s_failed = false;           // creating the window or excluding it from capture failed once: stop trying
static bool    s_error = false;
static UINT    s_dpi = 96;
static wchar_t s_title[64] = L"";
static wchar_t s_detail[128] = L"";

// Opifex colours
static const COLORREF kBg = RGB(0x15, 0x11, 0x0B), kBorder = RGB(0x2E, 0x26, 0x17), kText = RGB(0xF2, 0xEB, 0xDD),
                      kSub = RGB(0xA3, 0x96, 0x7E), kAmber = RGB(0xF2, 0xB5, 0x44), kOrange = RGB(0xE0, 0x78, 0x2F);

static int px(int v) { return MulDiv(v, (int)s_dpi, 96); }

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH bg = CreateSolidBrush(kBg);
        FillRect(dc, &rc, bg);
        DeleteObject(bg);
        HBRUSH border = CreateSolidBrush(kBorder);
        FrameRect(dc, &rc, border);
        DeleteObject(border);
        // accent dot: amber for saved, orange for a problem
        HBRUSH dot = CreateSolidBrush(s_error ? kOrange : kAmber);
        HGDIOBJ oldBrush = SelectObject(dc, dot);
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        const int d = px(10), cx = px(20), cy = px(23);
        Ellipse(dc, cx - d / 2, cy - d / 2, cx + d / 2 + 1, cy + d / 2 + 1);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(dot);

        SetBkMode(dc, TRANSPARENT);
        HFONT f1 = CreateFontW(-px(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HFONT f2 = CreateFontW(-px(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(dc, f1);
        SetTextColor(dc, kText);
        RECT t = { px(36), px(12), rc.right - px(14), px(34) };
        DrawTextW(dc, s_title, -1, &t, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, f2);
        SetTextColor(dc, kSub);
        RECT dt = { px(36), px(34), rc.right - px(14), px(56) };
        DrawTextW(dc, s_detail, -1, &dt, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, oldFont);
        DeleteObject(f1);
        DeleteObject(f2);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        KillTimer(h, 1);
        ShowWindow(h, SW_HIDE);
        return 0;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, m, w, l);
}

// Shows (or refreshes) the pop-up on the given monitor. Returns false if it could not be shown safely.
static bool show(HMONITOR mon, const wchar_t* title, const wchar_t* detail, bool error) {
    if (s_failed) return false;
    if (!s_wnd) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"PapyrusClipSavedNote";
        wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
        RegisterClassW(&wc);
        s_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
                                wc.lpszClassName, L"Papyrus", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
        if (!s_wnd) { s_failed = true; return false; }
        // WDA_EXCLUDEFROMCAPTURE (Windows 10 2004+): screen capture, including Papyrus itself, never sees this window
        if (!SetWindowDisplayAffinity(s_wnd, 0x11)) { DestroyWindow(s_wnd); s_wnd = nullptr; s_failed = true; return false; }
        SetLayeredWindowAttributes(s_wnd, 0, 242, LWA_ALPHA);
        const DWORD round = 2;                 // DWMWCP_ROUND on Windows 11; ignored on Windows 10
        DwmSetWindowAttribute(s_wnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof round);
    }
    wcsncpy(s_title, title, 63); s_title[63] = 0;
    wcsncpy(s_detail, detail, 127); s_detail[127] = 0;
    s_error = error;

    MONITORINFO mi{ sizeof mi };
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(mon, &mi);
    }
    // Move onto the monitor first so the window takes that monitor's scale, then size it for that scale.
    SetWindowPos(s_wnd, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, 10, 10, SWP_NOACTIVATE | SWP_NOREDRAW);
    s_dpi = GetDpiForWindow(s_wnd);
    if (!s_dpi) s_dpi = 96;
    const int w = px(300), h = px(68);
    const int x = mi.rcMonitor.right - w - px(24), y = mi.rcMonitor.top + px(24);
    SetWindowPos(s_wnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(s_wnd, nullptr, TRUE);
    UpdateWindow(s_wnd);
    SetTimer(s_wnd, 1, 2600, nullptr);
    return true;
}

static void close() {
    if (s_wnd) { DestroyWindow(s_wnd); s_wnd = nullptr; }
}

} // namespace note

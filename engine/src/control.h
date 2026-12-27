// Papyrus - the tray program.
//
// This is the small always-there part: a tray icon, the save hotkey, and the decision of when the recorder runs.
// The capture/encode pipeline does NOT run in this process. When the replay buffer should record, this process
// starts the same exe again as a hidden worker ("--replay --child"); stopping asks the worker to exit, which
// hands every byte of video memory and RAM back to Windows.
//
// The user interface is the separate Papyrus app (app\Papyrus.exe): it edits settings.ini, then posts
// WM_CTL_RELOAD / WM_CTL_ARM / WM_CTL_SAVE to this window, and reads state.txt to show what is going on.
// The small Win32 window in this file is only a fallback for when that app is not installed. Plain Win32.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <dwmapi.h>
#include "tier.h"
#include "notify.h"
#include <cstdio>
#include <cwchar>

namespace ctl {

static const wchar_t* const kStopEvent = L"Local\\Papyrus.Worker.Stop";
static const wchar_t* const kSaveEvent = L"Local\\Papyrus.Worker.Save";
static const wchar_t* const kPauseEvent = L"Local\\Papyrus.Worker.Pause";   // set = do not record right now
static const wchar_t* const kRecEvent = L"Local\\Papyrus.Worker.Record";          // set = a full recording should run
static const wchar_t* const kRecActiveEvent = L"Local\\Papyrus.Worker.Recording";   // set by the worker while a recording file is open
static const wchar_t* const kWndClass  = L"PapyrusControl";
static const wchar_t* const kMutex     = L"PapyrusControllerMutex";

enum { IDC_TOGGLE = 101, IDC_ALWAYS, IDC_SAVE, IDC_OPEN, IDC_HOTKEY, IDC_LEN, IDC_FPS, IDC_QUAL, IDC_MODE, IDC_MIC, IDM_SHOW = 201, IDM_EXIT, IDM_FOLDER, IDM_RECORD };
enum { WM_TRAY = WM_APP + 1, WM_SHOWME = WM_APP + 2, WM_RECOVERED = WM_APP + 3, TIMER_WATCH = 1 };
enum { WM_CTL_RELOAD = WM_APP + 10, WM_CTL_ARM = WM_APP + 11, WM_CTL_SAVE = WM_APP + 12, WM_CTL_RECORD = WM_APP + 13 };   // from the Papyrus app

static HWND   g_wnd, g_toggle, g_always, g_save, g_open, g_status, g_hotkey, g_len, g_fps, g_qual, g_est, g_mode, g_micBox;

// Settings (settings.ini)
static UINT s_vk = VK_F9, s_mods = MOD_CONTROL | MOD_SHIFT;
static UINT s_rvk = VK_F10, s_rmods = MOD_CONTROL | MOD_SHIFT;      // start / stop recording
static int  s_clip = 30, s_fps = 120, s_height = 2160;
static bool s_mic = false;              // record the microphone as its own track
static int  s_buffer = 0;               // replay buffer storage: 0 automatic, 1 memory, 2 SSD
static int  s_codec = 0;                // video format: 0 HEVC, 1 AV1
static int  s_encoder = 0;              // 0 automatic, 1 NVENC, 2 Windows hardware encoder
static wchar_t s_bufferDir[MAX_PATH];   // SSD buffer folder ("" = default)
static DWORD g_workerPid;               // the game process the running recorder is following (0 = none)
static HWND  g_workerWnd;               // the game window it records (fullscreen-games mode)
static int  s_mode = 0;                 // 0 = fullscreen games only (records just the game window), 1 = whole screen
static bool g_armed, g_paused;          // armed = the user switched the buffer on; the recorder may still be waiting
static ULONGLONG g_pausedSince;
static HANDLE g_evPause;
static HICON  g_icoWait;
static int    g_trayState = -1;
enum { PAUSE_STOP_AFTER_MS = 5 * 60 * 1000 };   // paused this long -> shut the recorder down and free its memory
static bool g_hotkeyOk, g_recKeyOk;
// Full recordings: g_rec = the user wants one; g_recActive = the worker has the file open (still true while it finishes).
static bool g_rec, g_recActive, g_recKeep, g_restart;     // g_restart = settings changed meanwhile, apply them afterwards
static long long g_recSince;                             // when it started (Unix milliseconds), for the app's clock
static ULONGLONG g_lostSince;                            // the recorded game's window has been gone since then
static int    g_workerMode;                              // capture mode the running worker was started with
static HANDLE g_evRec, g_evRecActive;
static wchar_t g_recMsg[200];                            // how the last recording ended, for the app
static int    g_recMsgNo;
static wchar_t g_recFile[MAX_PATH];                      // record-result.txt, written by the worker when a recording ends
static wchar_t g_workerLine[200];
static const int kClips[] = { 15, 30, 60, 90, 120 };
static const wchar_t* const kClipNames[] = { L"15 seconds", L"30 seconds", L"1 minute", L"1.5 minutes", L"2 minutes" };
static const int kFps[] = { 120, 60, 30 };
static const int kHeights[] = { 2160, 1440, 1080, 720, 480 };
static const wchar_t* const kHeightNames[] = { L"4K (2160p)", L"1440p", L"1080p", L"720p", L"480p" };
static HANDLE g_worker, g_evStop, g_evSave;
static bool   g_alwaysOn, g_balloonShown, g_exiting;
static wchar_t g_out[MAX_PATH], g_ini[MAX_PATH], g_err[MAX_PATH], g_stat[MAX_PATH], g_exe[MAX_PATH], g_state[MAX_PATH];
static wchar_t g_lastStatus[400];
static HICON  g_icoOn, g_icoOff;
static HFONT  g_font, g_fontBig;
static UINT   g_msgTaskbar;
static NOTIFYICONDATAW g_nid;
static int    g_dpi = 96;
static int S(int v) { return MulDiv(v, g_dpi, 96); }

// The tray icon: one of the Papyrus tray emblems (exe resources 2 white, 3 dark, 4 gold) with a small status
// dot in the corner: red = recording, amber = waiting for a game, none = off. Falls back to a plain disc.
static HICON makeIcon(int art_id, COLORREF dot, bool showDot = true) {
    const int n = 32;                                   // Windows scales it down for the tray
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi; bi.bV5Width = n; bi.bV5Height = -n; bi.bV5Planes = 1; bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    uint32_t* px = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0);
    if (!color || !px) { ReleaseDC(nullptr, dc); return LoadIconW(nullptr, IDI_APPLICATION); }
    // the app icon's own pixels, alpha included
    bool haveArt = false;
    if (HICON art = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(art_id), IMAGE_ICON, n, n, LR_DEFAULTCOLOR)) {
        ICONINFO ai{};
        if (GetIconInfo(art, &ai)) {
            BITMAPINFO q{};
            q.bmiHeader.biSize = sizeof q.bmiHeader; q.bmiHeader.biWidth = n; q.bmiHeader.biHeight = -n;
            q.bmiHeader.biPlanes = 1; q.bmiHeader.biBitCount = 32; q.bmiHeader.biCompression = BI_RGB;
            haveArt = ai.hbmColor && GetDIBits(dc, ai.hbmColor, 0, (UINT)n, px, &q, DIB_RGB_COLORS) == n;
            if (ai.hbmColor) DeleteObject(ai.hbmColor);
            if (ai.hbmMask) DeleteObject(ai.hbmMask);
        }
        DestroyIcon(art);
    }
    ReleaseDC(nullptr, dc);
    const uint32_t rgb = ((uint32_t)GetRValue(dot) << 16) | ((uint32_t)GetGValue(dot) << 8) | GetBValue(dot);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            uint32_t& c = px[y * n + x];
            if (!haveArt) {                                   // no icon art: a plain grey disc
                const double dx = x - 15.5, dy = y - 15.5;
                c = dx * dx + dy * dy <= 15.0 * 15.0 ? 0xFF2A2C30 : 0;
            }
            if (!showDot) continue;
            const double dx = x - 24.5, dy = y - 24.5, d2 = dx * dx + dy * dy;   // status dot, bottom-right
            if (d2 <= 7.5 * 7.5) c = 0xFF111214;                                 // dark edge so it reads on any icon
            if (d2 <= 5.5 * 5.5) c = 0xFF000000 | rgb;
        }
    HBITMAP mask = CreateBitmap(n, n, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON ico = CreateIconIndirect(&ii);
    DeleteObject(color); DeleteObject(mask);
    return ico ? ico : LoadIconW(nullptr, IDI_APPLICATION);
}

// White emblem on a dark taskbar, dark emblem on a light one; gold while recording.
static int trayArtFor() {
    DWORD v = 0, sz = sizeof v;
    const bool light = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                    L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS && v;
    return light ? 3 : 2;
}
static void makeTrayIcons() {
    HICON old[3] = { g_icoOn, g_icoOff, g_icoWait };
    const int art = trayArtFor();
    g_icoOn = makeIcon(4, RGB(230, 40, 40));
    g_icoOff = makeIcon(art, 0, false);
    g_icoWait = makeIcon(art, RGB(240, 170, 30));
    for (HICON h : old) if (h) DestroyIcon(h);
}

static bool workerOn() { return g_worker != nullptr; }

static void keyName(UINT s_vk, UINT s_mods, wchar_t* out, int cap) {
    out[0] = 0;
    if (s_mods & MOD_CONTROL) wcscat(out, L"Ctrl+");
    if (s_mods & MOD_ALT) wcscat(out, L"Alt+");
    if (s_mods & MOD_SHIFT) wcscat(out, L"Shift+");
    wchar_t key[32] = L"";
    if (s_vk >= VK_F1 && s_vk <= VK_F24) swprintf(key, 32, L"F%u", s_vk - VK_F1 + 1);
    else if ((s_vk >= 'A' && s_vk <= 'Z') || (s_vk >= '0' && s_vk <= '9')) { key[0] = (wchar_t)s_vk; key[1] = 0; }
    else if (!GetKeyNameTextW((LONG)(MapVirtualKeyW(s_vk, MAPVK_VK_TO_VSC) << 16), key, 32)) swprintf(key, 32, L"key %u", s_vk);
    wcsncat(out, key, cap - (int)wcslen(out) - 1);
}
static void hotkeyName(wchar_t* out, int cap) { keyName(s_vk, s_mods, out, cap); }

static void clipName(wchar_t* out, int cap) {
    if (s_clip < 60) swprintf(out, cap, L"%d seconds", s_clip);
    else if (s_clip == 60) swprintf(out, cap, L"minute");
    else if (s_clip == 90) swprintf(out, cap, L"1.5 minutes");
    else swprintf(out, cap, L"%d minutes", s_clip / 60);
}

static void loadSettings() {
    s_vk = GetPrivateProfileIntW(L"papyrus", L"hotkey_vk", VK_F9, g_ini);
    s_mods = GetPrivateProfileIntW(L"papyrus", L"hotkey_mods", MOD_CONTROL | MOD_SHIFT, g_ini) & (MOD_CONTROL | MOD_ALT | MOD_SHIFT);
    s_rvk = GetPrivateProfileIntW(L"papyrus", L"record_vk", VK_F10, g_ini);
    s_rmods = GetPrivateProfileIntW(L"papyrus", L"record_mods", MOD_CONTROL | MOD_SHIFT, g_ini) & (MOD_CONTROL | MOD_ALT | MOD_SHIFT);
    if (!s_rvk) { s_rvk = VK_F10; s_rmods = MOD_CONTROL | MOD_SHIFT; }
    s_clip = (int)GetPrivateProfileIntW(L"papyrus", L"clip_seconds", 30, g_ini);
    s_fps = (int)GetPrivateProfileIntW(L"papyrus", L"fps", 120, g_ini);
    s_height = (int)GetPrivateProfileIntW(L"papyrus", L"quality_height", 2160, g_ini);
    s_mode = GetPrivateProfileIntW(L"papyrus", L"capture_mode", 0, g_ini) == 1 ? 1 : 0;
    s_mic = GetPrivateProfileIntW(L"papyrus", L"microphone", 0, g_ini) != 0;
    s_codec = GetPrivateProfileIntW(L"papyrus", L"codec", 0, g_ini) == 1 ? 1 : 0;
    s_encoder = (int)GetPrivateProfileIntW(L"papyrus", L"encoder", 0, g_ini);
    if (s_encoder < 0 || s_encoder > 2) s_encoder = 0;
    s_buffer = (int)GetPrivateProfileIntW(L"papyrus", L"buffer_mode", 0, g_ini);
    if (s_buffer < 0 || s_buffer > 2) s_buffer = 0;
    GetPrivateProfileStringW(L"papyrus", L"buffer_dir", L"", s_bufferDir, MAX_PATH, g_ini);
    if (!s_vk) { s_vk = VK_F9; s_mods = MOD_CONTROL | MOD_SHIFT; }
    if (s_clip < 15 || s_clip > 120) s_clip = 30;
    if (s_fps != 120 && s_fps != 60 && s_fps != 30) s_fps = 120;
    if (s_height != 2160 && s_height != 1440 && s_height != 1080 && s_height != 720 && s_height != 480) s_height = 2160;
}
static void saveInt(const wchar_t* key, int v) {
    wchar_t t[16];
    swprintf(t, 16, L"%d", v);
    WritePrivateProfileStringW(L"papyrus", key, t, g_ini);
}
static void saveSettings() {
    saveInt(L"hotkey_vk", (int)s_vk); saveInt(L"hotkey_mods", (int)s_mods);
    saveInt(L"clip_seconds", s_clip); saveInt(L"fps", s_fps); saveInt(L"quality_height", s_height); saveInt(L"capture_mode", s_mode); saveInt(L"microphone", s_mic ? 1 : 0);
}

static void registerHotkey(bool on) {
    UnregisterHotKey(g_wnd, 1);
    g_hotkeyOk = on && RegisterHotKey(g_wnd, 1, s_mods | MOD_NOREPEAT, s_vk) != 0;
}

// The record hotkey works whenever Papyrus runs, also while clipping is off.
static void registerRecordKey() {
    UnregisterHotKey(g_wnd, 2);
    g_recKeyOk = !(s_rvk == s_vk && s_rmods == s_mods) && RegisterHotKey(g_wnd, 2, s_rmods | MOD_NOREPEAT, s_rvk) != 0;
}

// "Records at 2560x1440, 120 fps ... about 295 MB" - shown before the user turns the buffer on.
static void updateEstimate() {
    const uint32_t sw = (uint32_t)GetSystemMetrics(SM_CXSCREEN), sh = (uint32_t)GetSystemMetrics(SM_CYSCREEN);
    uint32_t w, h;
    papyrusEncodeSize(sw, sh, (uint32_t)s_height, &w, &h);
    int avg, mx;
    papyrusTier((uint64_t)w * h, s_fps, &avg, &mx);
    const double mb = (double)papyrusSlabBytes(avg, s_clip) / 1048576.0 + 65.0;
    wchar_t t[260];
    swprintf(t, 260, L"Records at %ux%u%ls, %d fps, about %d Mbps.\nMemory while the buffer is on: about %.0f MB.", w, h,
             (uint32_t)s_height > sh ? L" (your screen's own size)" : L"", s_fps, avg, mb);
    SetWindowTextW(g_est, t);
}

static void readSmallFile(const wchar_t* path, wchar_t* out, int cap) {
    out[0] = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[600];
    DWORD got = 0;
    ReadFile(f, buf, sizeof buf - 1, &got, nullptr);
    CloseHandle(f);
    buf[got] = 0;
    MultiByteToWideChar(CP_UTF8, 0, buf, -1, out, cap);
    out[cap - 1] = 0;
}

static void setTray(DWORD action) {
    const int state = g_recActive ? 3 : !(g_armed || g_rec) ? 0 : (workerOn() && !g_paused) ? 2 : 1;
    if (action == NIM_MODIFY && state == g_trayState) return;
    g_trayState = state;
    g_nid.hIcon = state >= 2 ? g_icoOn : state == 1 ? g_icoWait : g_icoOff;
    if (state == 3) wcscpy(g_nid.szTip, L"Papyrus - recording to a file");
    else swprintf(g_nid.szTip, 128, L"Papyrus - replay buffer %ls", state == 2 ? L"ON, recording" : state == 1 ? L"ON, waiting for a fullscreen game" : L"OFF");
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    Shell_NotifyIconW(action, &g_nid);
}

// Tells the Papyrus app what is going on: armed, tray state (0 off, 1 waiting, 2 recording) and the status line.
static void writeState() {
    static wchar_t last[860] = L"";
    wchar_t text[860];
    const int rec = g_recActive ? (g_rec ? 2 : 3) : g_rec ? 1 : 0;      // 0 off, 1 waiting to start, 2 recording, 3 saving
    swprintf(text, 860, L"armed=%d\nstate=%d\nrec=%d\nrec_since=%lld\nrec_key=%d\nrec_msg=%d|%ls\nstatus=%ls\n", g_armed ? 1 : 0, !g_armed ? 0 : (workerOn() && !g_paused) ? 2 : 1,
             rec, rec >= 2 ? g_recSince : 0LL, g_recKeyOk ? 1 : 0, g_recMsgNo, g_recMsg, g_lastStatus);
    if (!wcscmp(text, last)) return;
    wcscpy(last, text);
    char utf8[2600];
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof utf8, nullptr, nullptr);
    if (n <= 1) return;
    HANDLE f = CreateFileW(g_state, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(f, utf8, (DWORD)n - 1, &wr, nullptr);
    CloseHandle(f);
}

static void updateUi(const wchar_t* status) {
    SetWindowTextW(g_toggle, g_armed ? L"Replay buffer is ON      (click to turn off)" : L"Replay buffer is OFF      (click to turn on)");
    SendMessageW(g_toggle, BM_SETCHECK, g_armed ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_always, BM_SETCHECK, g_alwaysOn ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(g_save, workerOn() && g_armed);
    if (status && wcscmp(status, g_lastStatus) != 0) {
        wcsncpy(g_lastStatus, status, 399);
        SetWindowTextW(g_status, status);
    }
    setTray(NIM_MODIFY);
    writeState();
}

// The status line for the current state.
static void refreshStatus() {
    wchar_t hk[64], len[32], save[200], t[400];
    if (g_recActive || g_rec) {
        wchar_t rk[64];
        keyName(s_rvk, s_rmods, rk, 64);
        if (g_recActive && !g_rec) { updateUi(L"Saving the recording..."); return; }
        if (!g_recActive) {
            updateUi(workerOn() && !g_paused ? L"Starting the recording..." : L"The recording starts as soon as a fullscreen game is open.");
            return;
        }
        if (g_recKeyOk) swprintf(t, 400, L"Recording to a file. Press %ls to stop and save.", rk);
        else swprintf(t, 400, L"Recording to a file. Click Stop to save it.");
        if (g_restart) wcscat(t, L" New settings apply after that.");
        else if (g_armed && g_hotkeyOk) { hotkeyName(hk, 64); wcscat(t, L" "); wcscat(t, hk); wcscat(t, L" still saves clips."); }
        updateUi(t);
        return;
    }
    if (!g_armed) { updateUi(L"The replay buffer is off. Nothing is being recorded."); return; }
    hotkeyName(hk, 64);
    clipName(len, 32);
    if (g_hotkeyOk) swprintf(save, 200, L"Press %ls to save the last %ls.", hk, len);
    else swprintf(save, 200, L"Another program already uses %ls - pick a different hotkey below, or use Save clip now.", hk);
    if (!workerOn()) swprintf(t, 400, L"Waiting for a fullscreen game. Nothing is recorded until one is open.");
    else if (g_paused) swprintf(t, 400, L"Waiting for a fullscreen game. The game has closed, so nothing is recorded and clips cannot be saved until one is open.");
    else swprintf(t, 400, L"%ls %ls", g_workerLine[0] ? g_workerLine : L"Starting...", save);
    updateUi(t);
}

// --- Fullscreen app detection -------------------------------------------------------------------------------
static HWND g_appWnd;      // the fullscreen app or game we are recording for (kept while it is tabbed out)

static bool coversMainMonitor(HWND w) {
    HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
    if (mon != MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY)) return false;      // Papyrus records the main monitor
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    RECT r;
    if (!GetMonitorInfoW(mon, &mi) || !GetWindowRect(w, &r)) return false;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
}

// Programs that go fullscreen but are not games: browsers (fullscreen video), media players, launchers, chat,
// office and creative apps. Their fullscreen windows never start or count as a game.
static bool isNonGame(HWND w) {
    static const wchar_t* const names[] = {
        L"chrome.exe", L"msedge.exe", L"firefox.exe", L"opera.exe", L"opera_gx.exe", L"brave.exe", L"vivaldi.exe", L"arc.exe",
        L"iexplore.exe", L"librewolf.exe", L"waterfox.exe", L"zen.exe", L"msedgewebview2.exe",
        L"explorer.exe", L"applicationframehost.exe", L"systemsettings.exe", L"searchhost.exe", L"startmenuexperiencehost.exe",
        L"shellexperiencehost.exe", L"lockapp.exe", L"textinputhost.exe", L"screenclippinghost.exe", L"snippingtool.exe",
        L"vlc.exe", L"mpc-hc64.exe", L"mpc-hc.exe", L"mpc-be64.exe", L"mpc-be.exe", L"potplayermini64.exe", L"potplayermini.exe",
        L"wmplayer.exe", L"microsoft.media.player.exe", L"video.ui.exe", L"photos.exe", L"microsoft.photos.exe", L"mpv.exe",
        L"spotify.exe", L"discord.exe", L"discordptb.exe", L"discordcanary.exe", L"slack.exe", L"teams.exe", L"ms-teams.exe",
        L"zoom.exe", L"whatsapp.exe", L"telegram.exe", L"netflix.exe", L"plex.exe", L"kodi.exe",
        L"powerpnt.exe", L"winword.exe", L"excel.exe", L"onenote.exe", L"outlook.exe", L"acrobat.exe", L"acrord32.exe",
        L"code.exe", L"devenv.exe", L"notion.exe", L"obsidian.exe", L"claude.exe", L"chatgpt.exe",
        L"obs64.exe", L"obs32.exe", L"papyrus.exe", L"papyrus-engine.exe", L"streamlabs obs.exe", L"medal.exe",
        L"steamwebhelper.exe", L"epicgameslauncher.exe", L"battle.net.exe", L"riotclientux.exe", L"eadesktop.exe",
        L"ubisoftconnect.exe", L"galaxyclient.exe", L"xboxpcapp.exe", L"gamebar.exe", L"nvidia overlay.exe", L"nvidia app.exe",
        L"mstsc.exe", L"vmware.exe", L"vmconnect.exe", L"virtualboxvm.exe", L"parsecd.exe", L"moonlight.exe",
        L"photoshop.exe", L"premiere pro.exe", L"afterfx.exe", L"resolve.exe", L"blender.exe", L"figma.exe",
    };
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    wchar_t path[MAX_PATH] = L"";
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        DWORD n = MAX_PATH;
        if (!QueryFullProcessImageNameW(p, 0, path, &n)) path[0] = 0;
        CloseHandle(p);
    }
    if (!path[0]) return false;
    const wchar_t* exe = wcsrchr(path, L'\\');
    exe = exe ? exe + 1 : path;
    if (wcslen(exe) > 4 && !_wcsicmp(exe + wcslen(exe) - 4, L".scr")) return true;                       // screen savers
    for (const wchar_t* n : names) if (!_wcsicmp(exe, n)) return true;
    return false;
}

// A real game window that fills the main monitor and has no title bar (fullscreen or borderless).
// Overlays, the desktop, hidden windows and fullscreen non-game programs (see isNonGame) do not count.
static bool isFullscreenApp(HWND w) {
    if (!w || w == g_wnd || !IsWindowVisible(w) || IsIconic(w)) return false;
    const LONG ex = GetWindowLongW(w, GWL_EXSTYLE);
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) return false;        // overlays and helper windows
    if ((GetWindowLongW(w, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;             // has a title bar: an ordinary window
    if (GetWindow(w, GW_OWNER)) return false;
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd")) return false;   // the desktop itself
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return false;
    if (GetWindowTextLengthW(w) == 0) return false;
    return coversMainMonitor(w) && !isNonGame(w);
}

static BOOL CALLBACK findFullscreenProc(HWND w, LPARAM out) {
    if (isFullscreenApp(w)) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}

// True while a fullscreen app or game exists, whether it is in front or tabbed out:
//   - any fullscreen app window on the main monitor, in front or behind other windows (borderless games stay like that), or
//   - the one we were already recording for, now minimised (what an exclusive-fullscreen game does when you alt-tab).
static bool fullscreenAppRunning() {
    HWND fg = GetForegroundWindow();
    if (isFullscreenApp(fg)) { g_appWnd = fg; return true; }
    if (g_appWnd) {
        if (IsWindow(g_appWnd) && (IsIconic(g_appWnd) || isFullscreenApp(g_appWnd))) return true;
        g_appWnd = nullptr;                                                                  // it closed or left fullscreen
    }
    HWND found = nullptr;
    EnumWindows(findFullscreenProc, (LPARAM)&found);
    if (found) { g_appWnd = found; return true; }
    return false;
}

// A pop-up and/or a beep, as chosen in Settings.
static void tell(const wchar_t* title, const wchar_t* detail, bool bad) {
    const int mode = (int)GetPrivateProfileIntW(L"papyrus", L"save_notify", 3, g_ini);
    note::loadTheme(g_ini);
    const bool shown = (mode & 2) && note::show(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), title, detail, bad);
    if ((mode & 1) || ((mode & 2) && !shown)) Beep(bad ? 300 : 1000, bad ? 150 : 80);
}

static void endRecording() { g_rec = false; ResetEvent(g_evRec); }

static DWORD WINAPI recoverThread(void*) {
    if (const int n = recoverRecordings()) PostMessageW(g_wnd, WM_RECOVERED, (WPARAM)n, 0);
    return 0;
}
static void recoverSoon() { if (HANDLE h = CreateThread(nullptr, 0, recoverThread, nullptr, 0, nullptr)) CloseHandle(h); }

// Follows what the worker does with a recording: notices that it started, and that it ended (and how).
static void recPoll() {
    if (WaitForSingleObject(g_evRecActive, 0) == WAIT_OBJECT_0) {
        if (g_recActive) return;
        g_recActive = true;
        g_lostSince = 0;
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        g_recSince = (long long)((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ull) - 11644473600000ll;
        if (g_rec) {
            wchar_t rk[64], t[120];
            keyName(s_rvk, s_rmods, rk, 64);
            if (g_recKeyOk) swprintf(t, 120, L"%ls stops and saves it.", rk);
            else wcscpy(t, L"Stop it in Papyrus or from the tray icon.");
            tell(L"Recording started", t, false);
        }
        return;
    }
    wchar_t r[400];
    readSmallFile(g_recFile, r, 400);
    if (r[0]) {
        DeleteFileW(g_recFile);
        g_recActive = false;
        if (!g_recKeep) endRecording();
        const wchar_t* text = r[1] ? r + 2 : L"";
        swprintf(g_recMsg, 200, L"%ls%ls", r[0] == L'1' ? L"Recording saved. " : L"Recording problem: ", text);
        g_recMsgNo++;
        tell(r[0] == L'1' ? L"Recording saved" : L"Recording problem", text, r[0] != L'1');
    } else if (g_recActive && !workerOn()) {                 // the worker died: the tray program finishes the file
        g_recActive = false;
        endRecording();
        recoverSoon();
    }
}

static bool startWorker() {
    if (workerOn()) return true;
    ResetEvent(g_evStop);
    ResetEvent(g_evSave);
    ResetEvent(g_evPause);
    ResetEvent(g_evRecActive);
    if (!g_rec) ResetEvent(g_evRec);
    g_paused = false;
    g_lostSince = 0;
    g_restart = false;
    g_workerMode = s_mode;
    DeleteFileW(g_err);
    DeleteFileW(g_stat);
    // In fullscreen-only mode the game's own sound goes on a separate track from everything else.
    g_workerPid = 0;
    g_workerWnd = nullptr;
    if (s_mode == 0) {
        if (!g_appWnd) return false;                       // fullscreen-games mode never records without a game
        g_workerWnd = g_appWnd;
        GetWindowThreadProcessId(g_appWnd, &g_workerPid);
    }
    wchar_t cmd[2 * MAX_PATH + 300], extra[MAX_PATH + 200] = L"";
    if (g_workerPid) swprintf(extra, 120, L" --game-pid %lu --window %llu", g_workerPid, (unsigned long long)(uintptr_t)g_workerWnd);
    if (s_mic) wcscat(extra, L" --mic");
    if (s_codec == 1) wcscat(extra, L" --codec av1");
    if (s_encoder == 1) wcscat(extra, L" --encoder nvenc");
    else if (s_encoder == 2) wcscat(extra, L" --encoder windows");
    wcscat(extra, s_buffer == 1 ? L" --buffer ram" : s_buffer == 2 ? L" --buffer disk" : L" --buffer auto");
    if (s_bufferDir[0] && !wcschr(s_bufferDir, L'"')) {
        size_t n = wcslen(extra);
        swprintf(extra + n, MAX_PATH + 200 - n, L" --buffer-dir \"%ls\"", s_bufferDir);
    }
    swprintf(cmd, 2 * MAX_PATH + 300, L"\"%ls\" --replay --child --no-hotkey --parent %lu --clip %d --fps %d --height %d%ls", g_exe,
             GetCurrentProcessId(), s_clip, s_fps, s_height, extra);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        wchar_t msg[160];
        swprintf(msg, 160, L"Could not start the recorder (Windows error %lu).", GetLastError());
        g_armed = false;
        endRecording();
        UnregisterHotKey(g_wnd, 1);
        updateUi(msg);
        return false;
    }
    CloseHandle(pi.hThread);
    g_worker = pi.hProcess;
    g_workerLine[0] = 0;
    return true;
}

static void stopWorker() {
    if (!workerOn()) return;
    SetEvent(g_evStop);
    // A recording being finished gets the time it needs; if it is cut off anyway, the next start recovers it.
    const bool recording = WaitForSingleObject(g_evRecActive, 0) == WAIT_OBJECT_0;
    if (recording) g_recActive = true;
    if (WaitForSingleObject(g_worker, recording ? 60000 : 8000) != WAIT_OBJECT_0) { TerminateProcess(g_worker, 1); WaitForSingleObject(g_worker, 2000); }
    CloseHandle(g_worker);
    g_worker = nullptr;
    g_paused = false;
    ResetEvent(g_evRecActive);
    recPoll();
}

// Decides what the recorder should be doing right now. Called twice a second and after every change.
static void evaluate() {
    recPoll();
    if (g_restart && !g_recActive) { g_restart = false; stopWorker(); }          // settings changed during the recording
    if (!g_armed && !g_rec && !g_recActive) { stopWorker(); refreshStatus(); return; }
    const int mode = g_recActive && workerOn() ? g_workerMode : s_mode;
    const bool want = mode == 1 || fullscreenAppRunning();
    if (g_recActive && workerOn() && mode == 0) {
        // A recording belongs to one game. While its window is gone nothing is recorded, and after 3 seconds (or at
        // once when another game is up) the recording ends and is saved.
        const bool there = g_workerWnd && IsWindow(g_workerWnd) && (IsIconic(g_workerWnd) || isFullscreenApp(g_workerWnd));
        if (!there) {
            if (!g_paused) { SetEvent(g_evPause); g_paused = true; g_pausedSince = GetTickCount64(); }
            if (!g_lostSince) g_lostSince = GetTickCount64();
            DWORD pid = 0;
            if (want && g_appWnd) GetWindowThreadProcessId(g_appWnd, &pid);
            if (g_rec && pid && pid == g_workerPid) {        // same game, new window: save this part, carry on in a new file
                g_recKeep = true;
                stopWorker();
                g_recKeep = false;
                startWorker();
            } else if (g_rec && (pid || GetTickCount64() - g_lostSince > 3000)) endRecording();
            refreshStatus();
            return;
        }
        g_lostSince = 0;
    }
    if (want) {
        if (!workerOn()) { if (!startWorker()) { refreshStatus(); return; } }
        else if (mode == 0) {
            // The recorder captures one game window. If that window is gone (game closed, or it made a new window)
            // and another game window is up, restart on the new one so its picture and sound are recorded.
            const bool oldOk = g_workerWnd && IsWindow(g_workerWnd) && (IsIconic(g_workerWnd) || isFullscreenApp(g_workerWnd));
            if (!oldOk && g_appWnd && g_appWnd != g_workerWnd) { stopWorker(); if (!startWorker()) { refreshStatus(); return; } }
            else if (g_paused) { ResetEvent(g_evPause); g_paused = false; }
        } else if (g_paused) { ResetEvent(g_evPause); g_paused = false; }
    } else if (workerOn()) {
        if (!g_paused) { SetEvent(g_evPause); g_paused = true; g_pausedSince = GetTickCount64(); }
        else if (GetTickCount64() - g_pausedSince > PAUSE_STOP_AFTER_MS) stopWorker();
    }
    refreshStatus();
}

// Save hotkey / "Save clip now": only while the recorder is actually recording. In fullscreen-games mode with no
// game open there is nothing to save, and the pop-up (or a low beep) says so.
static void requestSave() {
    if (!g_armed) return;
    if (workerOn() && !g_paused) { SetEvent(g_evSave); return; }
    tell(L"Clip not saved", L"No fullscreen game is open.", true);
}

// Record hotkey / Record button: start a recording, or stop the one that runs and save it.
static void requestRecord(bool on) {
    if (on == g_rec) return;
    if (!on) {
        const bool waiting = !g_recActive;
        endRecording();
        evaluate();
        if (waiting && !g_recActive) tell(L"Recording cancelled", L"Nothing was recorded.", false);
        return;
    }
    if (g_recActive) return;                                 // the last one is still being saved
    DeleteFileW(g_recFile);
    g_rec = true;
    SetEvent(g_evRec);
    evaluate();
    if (g_rec && (!workerOn() || g_paused)) tell(L"Ready to record", L"It starts when a fullscreen game opens.", false);
}

// Settings the recorder reads at start-up changed: restart it, or, during a recording, once that has ended.
static void restartWorker() { if (g_recActive) g_restart = true; else stopWorker(); }

static void arm(bool on) {
    g_armed = on;
    registerHotkey(on);
    evaluate();
}

// A setting that the recorder reads at start-up changed: restart it if it is running.
static void settingsChanged() {
    saveSettings();
    updateEstimate();
    restartWorker();
    evaluate();
}

static void setAlwaysOn(bool on) {
    g_alwaysOn = on;
    WritePrivateProfileStringW(L"papyrus", L"always_on", on ? L"1" : L"0", g_ini);
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        if (on) {
            wchar_t cmd[MAX_PATH + 16];
            swprintf(cmd, MAX_PATH + 16, L"\"%ls\" --tray", g_exe);
            RegSetValueExW(key, L"Papyrus", 0, REG_SZ, (const BYTE*)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
        } else RegDeleteValueW(key, L"Papyrus");
        RegCloseKey(key);
    }
}

// Opens the Papyrus app (clips, editor and settings). Returns false if it is not installed.
static bool openApp() {
    wchar_t path[MAX_PATH];
    wcscpy(path, g_exe);
    if (wchar_t* slash = wcsrchr(path, L'\\')) *slash = 0;
    wcscat(path, L"\\app\\Papyrus.exe");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return false;
    ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);
    return true;
}

// "Show Papyrus": the app if it is installed, otherwise the small built-in window.
static void showWindow() {
    if (openApp()) return;
    ShowWindow(g_wnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_wnd);
}

static void quit() {
    g_exiting = true;
    g_armed = false;
    endRecording();
    stopWorker();
    UnregisterHotKey(g_wnd, 1);
    UnregisterHotKey(g_wnd, 2);
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    DestroyWindow(g_wnd);
}

static void trayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_armed ? MF_CHECKED : 0), IDC_TOGGLE, L"Replay buffer on");
    AppendMenuW(m, MF_STRING | (g_alwaysOn ? MF_CHECKED : 0), IDC_ALWAYS, L"Always on (start with Windows)");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_recActive && !g_rec ? MF_GRAYED : 0), IDM_RECORD,
                g_recActive && !g_rec ? L"Saving the recording..." : g_recActive ? L"Stop recording and save" : g_rec ? L"Cancel recording" : L"Start recording");
    AppendMenuW(m, MF_STRING | (workerOn() && g_armed ? 0 : MF_GRAYED), IDC_SAVE, L"Save clip now");
    AppendMenuW(m, MF_STRING, IDM_FOLDER, L"Open clips folder");
    AppendMenuW(m, MF_STRING, IDM_SHOW, L"Open Papyrus");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit Papyrus");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    PostMessageW(g_wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == g_msgTaskbar && g_msgTaskbar) { setTray(NIM_ADD); return 0; }      // Explorer restarted
    switch (msg) {
    case WM_SETTINGCHANGE:                                                     // taskbar went light or dark
        if (lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) {
            makeTrayIcons();
            g_trayState = -1;
            setTray(NIM_MODIFY);
        }
        break;
    case WM_CTL_RECORD:
        requestRecord(wp != 0);
        return 0;
    case WM_RECOVERED: {
        wchar_t t[120];
        if (wp == 1) wcscpy(t, L"It was cut off, but it's saved in your recordings.");
        else swprintf(t, 120, L"%d recordings were cut off, but they're saved.", (int)wp);
        tell(L"Recording recovered", t, false);
        return 0;
    }
    case WM_HOTKEY:
        if (wp == 2) { requestRecord(!g_rec); return 0; }
        requestSave();
        return 0;
    case WM_CTL_SAVE:
        requestSave();
        return 0;
    case WM_CTL_ARM:
        arm(wp != 0);
        return 0;
    case WM_CTL_RELOAD: {                                   // the Papyrus app changed settings.ini
        const int oldClip = s_clip, oldFps = s_fps, oldHeight = s_height;
        const bool oldMic = s_mic;
        const int oldBuffer = s_buffer, oldCodec = s_codec, oldEncoder = s_encoder;
        wchar_t oldDir[MAX_PATH];
        wcscpy(oldDir, s_bufferDir);
        const UINT oldVk = s_vk, oldMods = s_mods, oldRvk = s_rvk, oldRmods = s_rmods;
        const int oldMode = s_mode;
        loadSettings();
        const bool always = GetPrivateProfileIntW(L"papyrus", L"always_on", 0, g_ini) != 0;
        if (always != g_alwaysOn) setAlwaysOn(always);
        if ((oldVk != s_vk || oldMods != s_mods) && g_armed) registerHotkey(true);
        if (oldVk != s_vk || oldMods != s_mods || oldRvk != s_rvk || oldRmods != s_rmods) registerRecordKey();
        if (oldClip != s_clip || oldFps != s_fps || oldHeight != s_height || oldMic != s_mic || oldBuffer != s_buffer || oldCodec != s_codec || oldEncoder != s_encoder ||
            _wcsicmp(oldDir, s_bufferDir) != 0 || oldMode != s_mode) { updateEstimate(); restartWorker(); }
        evaluate();
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == CBN_SELCHANGE) {
            const int sel = (int)SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0);
            if (sel < 0) return 0;
            if (LOWORD(wp) == IDC_LEN && s_clip != kClips[sel]) { s_clip = kClips[sel]; settingsChanged(); }
            else if (LOWORD(wp) == IDC_FPS && s_fps != kFps[sel]) { s_fps = kFps[sel]; settingsChanged(); }
            else if (LOWORD(wp) == IDC_QUAL && s_height != kHeights[sel]) { s_height = kHeights[sel]; settingsChanged(); }
            else if (LOWORD(wp) == IDC_MODE && s_mode != sel) { s_mode = sel; settingsChanged(); }
            return 0;
        }
        if (LOWORD(wp) == IDC_MIC) {
            s_mic = SendMessageW(g_micBox, BM_GETCHECK, 0, 0) == BST_CHECKED;
            settingsChanged();
            return 0;
        }
        if (LOWORD(wp) == IDC_HOTKEY) {
            if (HIWORD(wp) == EN_CHANGE) {
                const WORD hk = (WORD)SendMessageW(g_hotkey, HKM_GETHOTKEY, 0, 0);
                const UINT vk = LOBYTE(hk), f = HIBYTE(hk);
                const UINT mods = ((f & HOTKEYF_SHIFT) ? MOD_SHIFT : 0) | ((f & HOTKEYF_CONTROL) ? MOD_CONTROL : 0) | ((f & HOTKEYF_ALT) ? MOD_ALT : 0);
                if (vk && vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU && (vk != s_vk || mods != s_mods)) {
                    s_vk = vk; s_mods = mods;
                    saveSettings();
                    if (g_armed) { registerHotkey(true); refreshStatus(); }
                }
            }
            return 0;
        }
        switch (LOWORD(wp)) {
        case IDC_TOGGLE: arm(!g_armed); return 0;
        case IDC_ALWAYS: setAlwaysOn(!g_alwaysOn); updateUi(nullptr); return 0;
        case IDC_SAVE:   requestSave(); return 0;
        case IDM_RECORD: requestRecord(!g_rec); return 0;
        case IDC_OPEN:   showWindow(); return 0;
        case IDM_FOLDER: {                                  // the folder picked in the app, else the default
            wchar_t d[MAX_PATH] = L"";
            GetPrivateProfileStringW(L"papyrus", L"clips_dir", L"", d, MAX_PATH, g_ini);
            ShellExecuteW(nullptr, L"open", d[0] && GetFileAttributesW(d) != INVALID_FILE_ATTRIBUTES ? d : g_out, nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        case IDM_SHOW:   showWindow(); return 0;
        case IDM_EXIT:   quit(); return 0;
        }
        break;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) showWindow();
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) trayMenu();
        return 0;
    case WM_SHOWME:
        showWindow();
        return 0;
    case WM_TIMER:
        if (wp == TIMER_WATCH) {
            if (workerOn() && WaitForSingleObject(g_worker, 0) == WAIT_OBJECT_0) {      // the recorder stopped by itself
                CloseHandle(g_worker);
                g_worker = nullptr;
                g_armed = false;
                g_paused = false;
                if (WaitForSingleObject(g_evRecActive, 0) == WAIT_OBJECT_0) { g_recActive = true; ResetEvent(g_evRecActive); }
                recPoll();
                endRecording();
                UnregisterHotKey(w, 1);
                wchar_t err[400], msg[480];
                readSmallFile(g_err, err, 400);
                swprintf(msg, 480, L"The recorder stopped: %ls", err[0] ? err : L"unknown reason - see the log folder.");
                updateUi(msg);
                showWindow();
            } else if (g_armed || g_rec || g_recActive || workerOn()) {
                if (workerOn() && !g_workerLine[0]) readSmallFile(g_stat, g_workerLine, 200);
                evaluate();
            }
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE:
        ShowWindow(w, SW_HIDE);                                               // keep running in the tray
        if (!g_balloonShown) {
            g_balloonShown = true;
            g_nid.uFlags = NIF_INFO;
            wcscpy(g_nid.szInfoTitle, L"Papyrus is still running");
            wcscpy(g_nid.szInfo, L"Click the Papyrus icon near the clock to open it again. Right-click it to exit.");
            g_nid.szInfo[255] = 0;
            g_nid.dwInfoFlags = NIIF_INFO;
            Shell_NotifyIconW(NIM_MODIFY, &g_nid);
        }
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) { endRecording(); stopWorker(); UnregisterHotKey(w, 1); UnregisterHotKey(w, 2); Shell_NotifyIconW(NIM_DELETE, &g_nid); }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int cx, int cy, int id, HFONT f) {
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(cx), S(cy), g_wnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE);
    return h;
}

// outDir = clips folder, dataDir = %LOCALAPPDATA%\Opifex\Papyrus, hotkeyText e.g. "Ctrl+Shift+F9"
static int run(bool startHidden, const wchar_t* outDir, const wchar_t* dataDir, const wchar_t* versionText) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutex);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {                    // already running: just show it
        if (HWND other = FindWindowW(kWndClass, nullptr)) { if (!startHidden) PostMessageW(other, WM_SHOWME, 0, 0); }
        return 0;
    }
    wcscpy(g_out, outDir);
    swprintf(g_ini, MAX_PATH, L"%ls\\settings.ini", dataDir);
    swprintf(g_err, MAX_PATH, L"%ls\\last-error.txt", dataDir);
    swprintf(g_stat, MAX_PATH, L"%ls\\status.txt", dataDir);
    swprintf(g_state, MAX_PATH, L"%ls\\state.txt", dataDir);
    swprintf(g_recFile, MAX_PATH, L"%ls\\record-result.txt", dataDir);
    DeleteFileW(g_recFile);
    GetModuleFileNameW(nullptr, g_exe, MAX_PATH);
    g_alwaysOn = GetPrivateProfileIntW(L"papyrus", L"always_on", 0, g_ini) != 0;
    loadSettings();
    INITCOMMONCONTROLSEX icc{ sizeof icc, ICC_HOTKEY_CLASS };
    InitCommonControlsEx(&icc);
    g_evStop = CreateEventW(nullptr, TRUE, FALSE, kStopEvent);
    g_evSave = CreateEventW(nullptr, FALSE, FALSE, kSaveEvent);
    g_evPause = CreateEventW(nullptr, TRUE, FALSE, kPauseEvent);
    g_evRec = CreateEventW(nullptr, TRUE, FALSE, kRecEvent);
    g_evRecActive = CreateEventW(nullptr, TRUE, FALSE, kRecActiveEvent);

    g_dpi = (int)GetDpiForSystem();
    g_font = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fontBig = CreateFontW(-S(22), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    makeTrayIcons();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = kWndClass;
    wc.hIcon = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.hIconSm = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{ 0, 0, S(440), S(632) };
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    const int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    g_wnd = CreateWindowExW(0, kWndClass, L"Papyrus recorder", style, (GetSystemMetrics(SM_CXSCREEN) - ww) / 2, (GetSystemMetrics(SM_CYSCREEN) - wh) / 2,
                            ww, wh, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd) return 1;

    mk(L"STATIC", L"Papyrus", 0, 20, 14, 200, 32, 0, g_fontBig);
    mk(L"STATIC", versionText, SS_RIGHT, 220, 24, 200, 20, 0, g_font);
    g_toggle = mk(L"BUTTON", L"", BS_AUTOCHECKBOX | BS_PUSHLIKE | WS_TABSTOP, 20, 56, 400, 46, IDC_TOGGLE, g_font);
    g_status = mk(L"STATIC", L"", 0, 20, 110, 400, 58, 0, g_font);

    mk(L"STATIC", L"Record", 0, 20, 180, 150, 22, 0, g_font);
    g_mode = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 180, 176, 240, 220, IDC_MODE, g_font);
    SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)L"Fullscreen games only");
    SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)L"Whole screen (desktop too)");
    SendMessageW(g_mode, CB_SETCURSEL, s_mode, 0);
    mk(L"STATIC", L"Save hotkey", 0, 20, 214, 150, 22, 0, g_font);
    g_hotkey = mk(HOTKEY_CLASSW, L"", WS_BORDER | WS_TABSTOP, 180, 210, 240, 26, IDC_HOTKEY, g_font);
    SendMessageW(g_hotkey, HKM_SETRULES, HKCOMB_NONE | HKCOMB_S, MAKELPARAM(HOTKEYF_CONTROL | HOTKEYF_SHIFT, 0));
    SendMessageW(g_hotkey, HKM_SETHOTKEY, MAKEWORD(s_vk, ((s_mods & MOD_SHIFT) ? HOTKEYF_SHIFT : 0) | ((s_mods & MOD_CONTROL) ? HOTKEYF_CONTROL : 0) |
                                                         ((s_mods & MOD_ALT) ? HOTKEYF_ALT : 0)), 0);
    mk(L"STATIC", L"Clip length", 0, 20, 248, 150, 22, 0, g_font);
    g_len = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 180, 244, 240, 220, IDC_LEN, g_font);
    for (int i = 0; i < 5; i++) { SendMessageW(g_len, CB_ADDSTRING, 0, (LPARAM)kClipNames[i]); if (kClips[i] == s_clip) SendMessageW(g_len, CB_SETCURSEL, i, 0); }
    mk(L"STATIC", L"Frame rate", 0, 20, 282, 150, 22, 0, g_font);
    g_fps = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 180, 278, 240, 220, IDC_FPS, g_font);
    for (int i = 0; i < 3; i++) {
        wchar_t t[16]; swprintf(t, 16, L"%d fps", kFps[i]);
        SendMessageW(g_fps, CB_ADDSTRING, 0, (LPARAM)t);
        if (kFps[i] == s_fps) SendMessageW(g_fps, CB_SETCURSEL, i, 0);
    }
    mk(L"STATIC", L"Quality", 0, 20, 316, 150, 22, 0, g_font);
    g_qual = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 180, 312, 240, 220, IDC_QUAL, g_font);
    for (int i = 0; i < 5; i++) { SendMessageW(g_qual, CB_ADDSTRING, 0, (LPARAM)kHeightNames[i]); if (kHeights[i] == s_height) SendMessageW(g_qual, CB_SETCURSEL, i, 0); }
    g_micBox = mk(L"BUTTON", L"Record my microphone too (as a separate sound track)", BS_AUTOCHECKBOX | WS_TABSTOP, 20, 346, 400, 24, IDC_MIC, g_font);
    SendMessageW(g_micBox, BM_SETCHECK, s_mic ? BST_CHECKED : BST_UNCHECKED, 0);
    g_est = mk(L"STATIC", L"", 0, 20, 378, 400, 60, 0, g_font);
    updateEstimate();

    g_always = mk(L"BUTTON", L"Always on: start Papyrus when Windows starts and turn the replay buffer on", BS_AUTOCHECKBOX | BS_MULTILINE | BS_TOP | WS_TABSTOP,
                  20, 446, 400, 40, IDC_ALWAYS, g_font);
    g_save = mk(L"BUTTON", L"Save clip now", BS_PUSHBUTTON | WS_TABSTOP, 20, 494, 194, 34, IDC_SAVE, g_font);
    g_open = mk(L"BUTTON", L"Clips and editor", BS_PUSHBUTTON | WS_TABSTOP, 226, 494, 194, 34, IDC_OPEN, g_font);
    mk(L"STATIC", L"Sound: the game, Spotify and Discord each get their own track. Changing a setting while recording restarts the buffer. Closing this window keeps Papyrus in the tray; right-click its icon to exit.",
       0, 20, 538, 400, 86, 0, g_font);

    g_nid.cbSize = sizeof g_nid;
    g_nid.hWnd = g_wnd;
    g_nid.uID = 1;
    g_nid.uCallbackMessage = WM_TRAY;
    g_msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");
    setTray(NIM_ADD);
    SetTimer(g_wnd, TIMER_WATCH, 500, nullptr);

    registerRecordKey();
    recoverSoon();                                          // recordings a crash or power cut left behind
    refreshStatus();
    if (g_alwaysOn) arm(true);
    if (!startHidden) showWindow();

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(g_wnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (!g_exiting) stopWorker();
    if (mutex) CloseHandle(mutex);
    return 0;
}

} // namespace ctl

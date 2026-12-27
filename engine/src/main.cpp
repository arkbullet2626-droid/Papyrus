// Papyrus engine - Milestone 1 (CLI proof)
// Windows Graphics Capture -> GPU BGRA->NV12 (ID3D11VideoProcessor) -> NVENC HEVC -> .mp4 file
//
// Rules this file follows (see docs/SPEC.md):
//   - a raw frame never leaves the GPU (no readback, no CPU colour conversion)
//   - no hooks, no injection: capture is the public Windows Graphics Capture API only
//   - nothing is heap-allocated per frame or per packet in steady state
//   - no network, no telemetry
//
// Build: see build.sh (cross-compiles with zig/clang to a single static x64 exe).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <avrt.h>
#include <psapi.h>
#include <pdh.h>
#include <hstring.h>
#include <mmsystem.h>
#include <shlobj.h>
#include <shellapi.h>
#include <conio.h>
#include <atomic>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <cmath>
#include <cwctype>
#include <clocale>

#include "wgc_abi.h"
#include "mp4.h"
#include "ring.h"
#include "tier.h"
#include "audio.h"
#include "edit.h"
int recoverRecordings();          // below; the tray program calls it
#include "control.h"
#include "notify.h"
#include "diskring.h"
#include "rec.h"
#include "mf_encoder.h"
#include "../../third_party/nv-codec-headers/nvEncodeAPI.h"

#ifndef PAPYRUS_VER
#define PAPYRUS_VER "dev"
#endif
#define PAPYRUS_VERSION PAPYRUS_VER " (Milestone 2)"

// ----------------------------------------------------------------------------------------------
// Logging
// ----------------------------------------------------------------------------------------------
static FILE* g_log = nullptr;
static CRITICAL_SECTION g_logLock;

static void logf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    EnterCriticalSection(&g_logLock);
    fputs(buf, stdout);
    fflush(stdout);
    if (g_log) { fputs(buf, g_log); fflush(g_log); }
    LeaveCriticalSection(&g_logLock);
}

static bool g_pauseAtExit = false;
static wchar_t g_errPath[MAX_PATH] = L"";    // worker mode: where a fatal error is left for the control window
static wchar_t g_statPath[MAX_PATH] = L"";
static void writeSmallFile(const wchar_t* path, const char* text) {
    if (!path[0]) return;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(f, text, (DWORD)strlen(text), &wr, nullptr);
    CloseHandle(f);
}
static void pauseIfAsked() {
    if (!g_pauseAtExit) return;
    printf("\nPress any key to close this window . . . ");
    fflush(stdout);
    _getwch();
}

[[noreturn]] static void fatal(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    logf("\nERROR: %s\n", buf);
    writeSmallFile(g_errPath, buf);
    logf("Papyrus stopped. Please send the whole text above (or the .log file) back so it can be fixed.\n");
    if (g_log) fclose(g_log);
    pauseIfAsked();
    ExitProcess(1);
}

static void hrcheck(HRESULT hr, const char* what) {
    if (FAILED(hr)) fatal("%s failed (HRESULT 0x%08lX)", what, (unsigned long)hr);
}

// ----------------------------------------------------------------------------------------------
// Time
// ----------------------------------------------------------------------------------------------
static int64_t g_qpf = 1;
static inline int64_t qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static inline double qpcMs(int64_t ticks) { return (double)ticks * 1000.0 / (double)g_qpf; }

// ----------------------------------------------------------------------------------------------
// Settings
// ----------------------------------------------------------------------------------------------
struct Settings {
    int      seconds     = 60;
    int      fps         = 120;
    int      bitrateMbps = 100;
    int      maxrateMbps = 150;
    int      monitor     = -1;      // -1 = primary
    int      delay       = 5;
    int      preset      = 0;       // P3 / P4 / P5, 0 = choose automatically
    int      codec       = 0;       // 0 = HEVC, 1 = AV1 (RTX 40 and newer; falls back to HEVC)
    int      encoder     = 0;       // 0 = automatic, 1 = NVIDIA NVENC, 2 = Windows hardware encoder (AMD, Intel, NVIDIA)
    bool     bitrateSet  = false;   // false = pick from the quality ladder
    bool     secondsSet  = false;
    bool     replay      = false;   // instant-replay mode: keep the last N seconds in RAM, save on hotkey
    int      clip        = 30;      // replay length in seconds
    int      autosave    = 0;       // test helper: save one clip automatically after this many seconds
    UINT     hkMods      = MOD_CONTROL | MOD_SHIFT;
    UINT     hkVk        = VK_F9;
    wchar_t  hkText[48]  = L"Ctrl+Shift+F9";
    bool     cursor      = true;
    bool     bench       = false;   // synthetic 3840x2160 encode benchmark, no capture
    bool     raw         = false;   // write a raw .h265 stream instead of .mp4
    bool     discard     = false;   // encode but do not write the file (for long soak tests)
    bool     list        = false;
    bool     pause       = false;   // wait for a key before the window closes (used by the Start menu shortcuts)
    bool     openClips   = false;   // just open the clips folder in Explorer
    wchar_t  outDir[MAX_PATH] = L"";
    bool     record      = false;   // record straight to a file
    bool     child       = false;   // hidden worker started by the control window
    bool     tray        = false;   // control window: start hidden in the tray
    DWORD    parentPid   = 0;
    // Clip editor jobs, run by the Studio app
    wchar_t  infoIn[MAX_PATH] = L"";   // --info FILE: describe a clip into --out
    wchar_t  editIn[MAX_PATH] = L"";   // --edit FILE: trim a clip into --out
    wchar_t  peaksIn[MAX_PATH] = L"";  // --peaks FILE: write each sound track's loudness outline into --out
    wchar_t  extractIn[MAX_PATH] = L"";  // --extract-audio FILE: every sound track as track-<n>.m4a into --outdir
    long long editStart  = 0, editEnd = -1;
    bool     editMix     = false;      // --mix: blend the kept sound tracks into one
    edit::TrackEdit edits[4];
    DWORD    gamePid     = 0;       // worker: process whose sound becomes the "Game" track
    HWND     window      = nullptr; // worker: record only this window (the fullscreen game) instead of the whole monitor
    int      bufferMode  = 0;       // replay buffer storage: 0 = automatic, 1 = memory, 2 = SSD
    wchar_t  bufferDir[MAX_PATH] = L"";   // SSD buffer folder (empty = %LOCALAPPDATA%\Opifex\Papyrus\buffer)
    bool     mic         = false;   // also record the default microphone as its own track
    bool     noAudio     = false;
    bool     noHotkey    = false;   // worker: the control window owns the hotkey
    int      height      = 0;       // wanted clip height (2160/1440/1080/720/480), 0 = same as the screen
    wchar_t  out[MAX_PATH] = L"";
};
static Settings g_cfg;

// ----------------------------------------------------------------------------------------------
// Shared counters (written by worker threads, read by the stats printer)
// ----------------------------------------------------------------------------------------------
static std::atomic<uint64_t> a_submitted{0}, a_completed{0};
static std::atomic<uint64_t> a_newFrames{0}, a_repeats{0}, a_srcSkipped{0};
static std::atomic<uint64_t> a_lateTicks{0}, a_droppedTicks{0};
static std::atomic<uint64_t> a_bytes{0}, a_keyframes{0};
static std::atomic<int64_t>  a_encTicksSum{0}, a_encTicksMax{0}, a_encTicksMaxAll{0}, a_encTicksTotal{0};
static std::atomic<int64_t>  a_lateMaxTicks{0};
static std::atomic<uint64_t> a_slotStalls{0}, a_ringStalls{0};
static std::atomic<bool>     g_stop{false};         // Ctrl+C
static std::atomic<bool>     g_captureDone{false};
static std::atomic<bool>     g_outputQuit{false};
static std::atomic<bool>     g_writerQuit{false};

// ----------------------------------------------------------------------------------------------
// Byte ring between the encoder-output thread and the low-priority disk writer.
// One slab, allocated once. Single producer, single consumer.
// ----------------------------------------------------------------------------------------------
struct ByteRing {
    uint8_t* buf = nullptr;
    uint64_t cap = 0;
    std::atomic<uint64_t> head{0};   // total bytes produced
    std::atomic<uint64_t> tail{0};   // total bytes consumed
    HANDLE evData = nullptr, evSpace = nullptr;

    void init(uint64_t bytes) {
        cap = bytes;
        buf = (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!buf) fatal("Could not allocate the %llu MB write buffer", (unsigned long long)(bytes >> 20));
        evData = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        evSpace = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    void push(const uint8_t* p, uint64_t n) {
        if (n > cap) fatal("Encoded packet (%llu bytes) is larger than the write buffer", (unsigned long long)n);
        while (cap - (head.load() - tail.load()) < n) {
            a_ringStalls++;
            WaitForSingleObject(evSpace, 5);
        }
        uint64_t off = head.load() % cap;
        uint64_t first = (n < cap - off) ? n : cap - off;
        memcpy(buf + off, p, (size_t)first);
        if (first < n) memcpy(buf, p + first, (size_t)(n - first));
        head.fetch_add(n);
        SetEvent(evData);
    }
};
static ByteRing g_ring;
static Mp4Mux        g_mp4;
static HevcParamSets g_ps;

// Instant replay state
static ReplayRing       g_replay;
static CRITICAL_SECTION g_replayLock;
static uint64_t         g_slabBytes = 0;
static DiskStore        g_disk;                 // the SSD buffer, when the ring lives on disk
static bool             g_onDisk = false;
static HANDLE           g_evSave = nullptr;
static std::atomic<bool>     g_forceKey{false};      // a recording starts: make the next frame a keyframe
static CRITICAL_SECTION g_bufFileLock;          // one reader of the SSD buffer file at a time (clip saver, recording)
static HANDLE           g_evPause = nullptr;    // worker: set by the control window while nothing should be recorded
static std::atomic<bool>     g_saveQuit{false};
static std::atomic<uint64_t> a_clipsSaved{0}, a_clipsFailed{0};
static wchar_t          g_outDir[MAX_PATH] = L"";
static wchar_t          g_settingsIni[MAX_PATH] = L"";   // shared with the tray program and the app
static uint8_t*         g_scratch = nullptr;
enum { SCRATCH_BYTES = 1 << 20 };
static HANDLE   g_file = INVALID_HANDLE_VALUE;

static DWORD WINAPI writerThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        uint64_t avail = g_ring.head.load() - g_ring.tail.load();
        if (avail == 0) {
            if (g_writerQuit.load()) break;
            WaitForSingleObject(g_ring.evData, 100);
            continue;
        }
        uint64_t off = g_ring.tail.load() % g_ring.cap;
        uint64_t chunk = avail;
        if (chunk > g_ring.cap - off) chunk = g_ring.cap - off;
        if (chunk > (4u << 20)) chunk = 4u << 20;
        DWORD written = 0;
        if (!WriteFile(g_file, g_ring.buf + off, (DWORD)chunk, &written, nullptr) || written != chunk)
            fatal("Writing the output file failed (Windows error %lu). Is the disk full?", GetLastError());
        g_ring.tail.fetch_add(chunk);
        SetEvent(g_ring.evSpace);
    }
    return 0;
}

// ----------------------------------------------------------------------------------------------
// D3D11 + video processor (GPU colour conversion BGRA -> NV12)
// ----------------------------------------------------------------------------------------------
static ID3D11Device*            g_dev  = nullptr;
static ID3D11DeviceContext*     g_ctx  = nullptr;
static ID3D11VideoDevice*       g_vdev = nullptr;
static ID3D11VideoContext*      g_vctx = nullptr;
static ID3D11VideoProcessorEnumerator* g_vpEnum = nullptr;
static ID3D11VideoProcessor*    g_vp   = nullptr;
static uint32_t g_srcW = 0, g_srcH = 0;   // capture size
static uint32_t g_encW = 0, g_encH = 0;   // encode size (even)
static wchar_t  g_adapterName[128] = L"";
static LUID     g_adapterLuid{};
static bool     g_useMf = false;                 // video goes through the Windows hardware encoder (mf_encoder.h)
static bool     g_hdrOn = false;

enum { POOL = 4 };                                       // NV12 textures / bitstream buffers / events
static ID3D11Texture2D*                 g_nv12[POOL] = {};
static ID3D11VideoProcessorOutputView*  g_nv12View[POOL] = {};

struct InputViewCacheEntry { ID3D11Texture2D* tex; ID3D11VideoProcessorInputView* view; };
enum { VIEW_CACHE = 8 };
static InputViewCacheEntry g_viewCache[VIEW_CACHE] = {};
static int  g_viewCacheCount = 0;
static bool g_copyPath = false;                          // fallback: copy the frame into our own texture first
static ID3D11Texture2D* g_copyTex = nullptr;
static ID3D11VideoProcessorInputView* g_copyView = nullptr;

static HMONITOR g_monitor = nullptr;

struct MonEnum { int want; int index; HMONITOR found; bool list; };
static BOOL CALLBACK monEnumProc(HMONITOR m, HDC, LPRECT, LPARAM lp) {
    MonEnum* e = (MonEnum*)lp;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(m, &mi);
    if (e->list)
        logf("  monitor %d: %ldx%ld at (%ld,%ld)%s  %ls\n", e->index,
             mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
             mi.rcMonitor.left, mi.rcMonitor.top, (mi.dwFlags & MONITORINFOF_PRIMARY) ? " [primary]" : "", mi.szDevice);
    if (e->index == e->want) e->found = m;
    e->index++;
    return TRUE;
}

static void createDevice() {
    IDXGIFactory1* factory = nullptr;
    hrcheck(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory), "CreateDXGIFactory1");
    IDXGIAdapter1* chosen = nullptr;
    DXGI_ADAPTER_DESC1 chosenDesc{};
    for (UINT a = 0; !chosen; a++) {
        IDXGIAdapter1* ad = nullptr;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT o = 0;; o++) {
            IDXGIOutput* out = nullptr;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            out->GetDesc(&od);
            if (od.Monitor == g_monitor) {
                chosen = ad;
                chosen->AddRef();
                ad->GetDesc1(&chosenDesc);
                IDXGIOutput6* out6 = nullptr;
                if (SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput6), (void**)&out6))) {
                    DXGI_OUTPUT_DESC1 d1{};
                    if (SUCCEEDED(out6->GetDesc1(&d1)))
                        g_hdrOn = (d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
                    out6->Release();
                }
            }
            out->Release();
            if (chosen) break;
        }
        ad->Release();
    }
    factory->Release();
    if (!chosen) fatal("Could not find the graphics card that drives the chosen monitor");
    wcsncpy(g_adapterName, chosenDesc.Description, 127);
    g_adapterLuid = chosenDesc.AdapterLuid;
    // NVENC directly on NVIDIA cards; Windows' own hardware encoder on AMD and Intel (or when chosen)
    const bool nvidia = chosenDesc.VendorId == 0x10DE;
    if (g_cfg.encoder == 1 && !nvidia)
        fatal("NVENC was chosen, but the monitor is driven by \"%ls\", which is not an NVIDIA card. Choose Automatic in Settings.",
              chosenDesc.Description);
    g_useMf = g_cfg.encoder == 2 || (g_cfg.encoder == 0 && !nvidia);

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDevice(chosen, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   levels, 2, D3D11_SDK_VERSION, &g_dev, &got, &g_ctx);
    hrcheck(hr, "D3D11CreateDevice");
    chosen->Release();

    ID3D10Multithread* mt = nullptr;
    if (SUCCEEDED(g_ctx->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) {
        mt->SetMultithreadProtected(TRUE);
        mt->Release();
    }
    hrcheck(g_dev->QueryInterface(__uuidof(ID3D11VideoDevice), (void**)&g_vdev), "Get ID3D11VideoDevice");
    hrcheck(g_ctx->QueryInterface(__uuidof(ID3D11VideoContext), (void**)&g_vctx), "Get ID3D11VideoContext");
}

static void createVideoProcessor() {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate.Numerator = (UINT)g_cfg.fps;  cd.InputFrameRate.Denominator = 1;
    cd.InputWidth = g_srcW;  cd.InputHeight = g_srcH;
    cd.OutputFrameRate = cd.InputFrameRate;
    cd.OutputWidth = g_encW; cd.OutputHeight = g_encH;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    hrcheck(g_vdev->CreateVideoProcessorEnumerator(&cd, &g_vpEnum), "CreateVideoProcessorEnumerator");
    hrcheck(g_vdev->CreateVideoProcessor(g_vpEnum, 0, &g_vp), "CreateVideoProcessor");

    g_vctx->VideoProcessorSetStreamFrameFormat(g_vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    g_vctx->VideoProcessorSetStreamOutputRate(g_vp, 0, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
    g_vctx->VideoProcessorSetStreamAutoProcessingMode(g_vp, 0, FALSE);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};     // full-range RGB (desktop)
    in.Usage = 0; in.RGB_Range = 0;
    g_vctx->VideoProcessorSetStreamColorSpace(g_vp, 0, &in);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out{};    // BT.709, studio range (16-235) - matches the VUI we signal in the stream
    out.Usage = 0; out.YCbCr_Matrix = 1; out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    g_vctx->VideoProcessorSetOutputColorSpace(g_vp, &out);

    for (int i = 0; i < POOL; i++) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = g_encW; td.Height = g_encH; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        // the Windows encoders of some cards want to be told the texture feeds a video encoder
        if (g_useMf) td.BindFlags |= D3D11_BIND_VIDEO_ENCODER;
        if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &g_nv12[i]))) td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (!g_nv12[i]) hrcheck(g_dev->CreateTexture2D(&td, nullptr, &g_nv12[i]), "Create NV12 texture");
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{};
        ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        hrcheck(g_vdev->CreateVideoProcessorOutputView(g_nv12[i], g_vpEnum, &ov, &g_nv12View[i]), "Create NV12 output view");
    }
}

// Returns the (cached) video-processor input view for a captured frame texture.
static ID3D11VideoProcessorInputView* inputViewFor(ID3D11Texture2D* tex) {
    if (!g_copyPath) {
        for (int i = 0; i < g_viewCacheCount; i++)
            if (g_viewCache[i].tex == tex) return g_viewCache[i].view;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
        iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ID3D11VideoProcessorInputView* view = nullptr;
        HRESULT hr = g_vdev->CreateVideoProcessorInputView(tex, g_vpEnum, &iv, &view);
        if (SUCCEEDED(hr)) {
            if (g_viewCacheCount == VIEW_CACHE) {            // pool was recreated: start over
                for (int i = 0; i < VIEW_CACHE; i++) { g_viewCache[i].view->Release(); g_viewCache[i].tex->Release(); }
                g_viewCacheCount = 0;
            }
            tex->AddRef();
            g_viewCache[g_viewCacheCount++] = { tex, view };
            return view;
        }
        // The driver refused to read the capture texture directly: fall back to one GPU->GPU copy.
        D3D11_TEXTURE2D_DESC sd{};
        tex->GetDesc(&sd);
        logf("note: direct conversion of capture textures not accepted (0x%08lX, bind flags 0x%X) - using GPU copy path\n",
             (unsigned long)hr, sd.BindFlags);
        D3D11_TEXTURE2D_DESC td = sd;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = 0; td.MiscFlags = 0; td.MipLevels = 1; td.ArraySize = 1;
        hrcheck(g_dev->CreateTexture2D(&td, nullptr, &g_copyTex), "Create copy texture");
        hrcheck(g_vdev->CreateVideoProcessorInputView(g_copyTex, g_vpEnum, &iv, &g_copyView), "Create input view (copy path)");
        g_copyPath = true;
    }
    g_ctx->CopyResource(g_copyTex, tex);
    return g_copyView;
}

// ----------------------------------------------------------------------------------------------
// Windows Graphics Capture (raw WinRT ABI, see wgc_abi.h)
// ----------------------------------------------------------------------------------------------
typedef HRESULT (WINAPI *RoInitialize_t)(int);
typedef HRESULT (WINAPI *RoGetActivationFactory_t)(HSTRING, REFIID, void**);
typedef HRESULT (WINAPI *WindowsCreateStringReference_t)(PCWSTR, UINT32, HSTRING_HEADER*, HSTRING*);
typedef HRESULT (WINAPI *CreateDirect3D11DeviceFromDXGIDevice_t)(IDXGIDevice*, IInspectable**);

static wgc::IGraphicsCaptureItem*        g_item = nullptr;
static IInspectable*                     g_rtDevice = nullptr;
static wgc::SizeInt32                    g_poolSize{};
static wgc::IDirect3D11CaptureFramePool* g_pool = nullptr;
static wgc::IGraphicsCaptureSession*     g_session = nullptr;
static bool g_borderOff = false, g_minIntervalSet = false;

static void* activationFactory(RoGetActivationFactory_t roGet, WindowsCreateStringReference_t mkStr,
                               const wchar_t* cls, REFIID iid) {
    HSTRING_HEADER hdr{};
    HSTRING hs = nullptr;
    hrcheck(mkStr(cls, (UINT32)wcslen(cls), &hdr, &hs), "WindowsCreateStringReference");
    void* p = nullptr;
    HRESULT hr = roGet(hs, iid, &p);
    if (FAILED(hr)) fatal("Windows Graphics Capture is not available (%ls, 0x%08lX). Windows 10 1903 or newer is required.",
                          cls, (unsigned long)hr);
    return p;
}

static void startCapture() {
    HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE d3d11 = GetModuleHandleW(L"d3d11.dll");
    if (!combase || !d3d11) fatal("Could not load combase.dll / d3d11.dll");
    auto roInit = (RoInitialize_t)(void*)GetProcAddress(combase, "RoInitialize");
    auto roGet  = (RoGetActivationFactory_t)(void*)GetProcAddress(combase, "RoGetActivationFactory");
    auto mkStr  = (WindowsCreateStringReference_t)(void*)GetProcAddress(combase, "WindowsCreateStringReference");
    auto mkDev  = (CreateDirect3D11DeviceFromDXGIDevice_t)(void*)GetProcAddress(d3d11, "CreateDirect3D11DeviceFromDXGIDevice");
    if (!roInit || !roGet || !mkStr || !mkDev) fatal("This Windows version is missing the WinRT capture entry points");
    HRESULT hr = roInit(1 /* multithreaded */);
    if (FAILED(hr) && hr != (HRESULT)0x80010106L /* RPC_E_CHANGED_MODE */) hrcheck(hr, "RoInitialize");

    // GraphicsCaptureItem: the game's own window in fullscreen-games mode (nothing else on screen can get into the
    // clip, even when you tab out), or the whole monitor in whole-screen mode
    auto interop = (wgc::IGraphicsCaptureItemInterop*)activationFactory(roGet, mkStr,
                        L"Windows.Graphics.Capture.GraphicsCaptureItem", wgc::IID_IGraphicsCaptureItemInterop);
    if (g_cfg.window) {
        hr = interop->CreateForWindow(g_cfg.window, wgc::IID_IGraphicsCaptureItem, (void**)&g_item);
        if (FAILED(hr)) fatal("Could not start capturing the game window (0x%08lX)", (unsigned long)hr);
    } else {
        hr = interop->CreateForMonitor(g_monitor, wgc::IID_IGraphicsCaptureItem, (void**)&g_item);
        if (FAILED(hr)) fatal("Could not start capturing this monitor (0x%08lX)", (unsigned long)hr);
    }
    interop->Release();
    wgc::SizeInt32 size{};
    hrcheck(g_item->get_Size(&size), "GraphicsCaptureItem.Size");
    if (size.Width < 2 || size.Height < 2) fatal("The game window has no size yet (%dx%d)", size.Width, size.Height);
    g_srcW = (uint32_t)size.Width;  g_srcH = (uint32_t)size.Height;
    g_poolSize = size;
    papyrusEncodeSize(g_srcW, g_srcH, (uint32_t)g_cfg.height, &g_encW, &g_encH);    // downscale on the GPU, never upscale

    // Wrap our D3D11 device for WinRT
    IDXGIDevice* dxgiDev = nullptr;
    hrcheck(g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev), "Get IDXGIDevice");
    IInspectable* insp = nullptr;
    hrcheck(mkDev(dxgiDev, &insp), "CreateDirect3D11DeviceFromDXGIDevice");
    dxgiDev->Release();
    IInspectable* rtDevice = nullptr;
    hrcheck(insp->QueryInterface(wgc::IID_IDirect3DDevice, (void**)&rtDevice), "Get IDirect3DDevice");
    insp->Release();

    // Free-threaded frame pool: we poll it from the capture thread, no dispatcher or callbacks needed
    auto statics = (wgc::IDirect3D11CaptureFramePoolStatics2*)activationFactory(roGet, mkStr,
                        L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", wgc::IID_IDirect3D11CaptureFramePoolStatics2);
    hrcheck(statics->CreateFreeThreaded(rtDevice, wgc::PixelFormat_B8G8R8A8UIntNormalized, 4, size, &g_pool),
            "Direct3D11CaptureFramePool.CreateFreeThreaded");
    statics->Release();
    g_rtDevice = rtDevice;                                  // kept: the pool is recreated if the game window changes size
    hrcheck(g_pool->CreateCaptureSession(g_item, &g_session), "CreateCaptureSession");

    // Optional features - each one is feature-detected by asking for its interface; missing = skip, never crash
    wgc::IGraphicsCaptureSession2* s2 = nullptr;
    if (SUCCEEDED(g_session->QueryInterface(wgc::IID_IGraphicsCaptureSession2, (void**)&s2))) {
        s2->put_IsCursorCaptureEnabled(g_cfg.cursor ? 1 : 0);
        s2->Release();
    }
    wgc::IGraphicsCaptureSession3* s3 = nullptr;
    if (SUCCEEDED(g_session->QueryInterface(wgc::IID_IGraphicsCaptureSession3, (void**)&s3))) {
        g_borderOff = SUCCEEDED(s3->put_IsBorderRequired(0));
        s3->Release();
    }
    wgc::IGraphicsCaptureSession5* s5 = nullptr;
    if (SUCCEEDED(g_session->QueryInterface(wgc::IID_IGraphicsCaptureSession5, (void**)&s5))) {
        // Half a frame interval: guarantees a fresh frame is ready for every encoder tick when the game is fast enough.
        wgc::TimeSpan ts{ 10000000LL / (g_cfg.fps * 2) };
        g_minIntervalSet = SUCCEEDED(s5->put_MinUpdateInterval(ts));
        s5->Release();
    }
    hrcheck(g_session->StartCapture(), "StartCapture");
}

static void closeFrame(wgc::IDirect3D11CaptureFrame* f) {
    wgc::IClosable* c = nullptr;
    if (SUCCEEDED(f->QueryInterface(wgc::IID_IClosable, (void**)&c))) { c->Close(); c->Release(); }
    f->Release();
}

// ----------------------------------------------------------------------------------------------
// NVENC
// ----------------------------------------------------------------------------------------------
static NV_ENCODE_API_FUNCTION_LIST g_nv{};
static void*   g_enc = nullptr;
static bool    g_async = false;
static NV_ENC_REGISTERED_PTR g_reg[POOL] = {};
static NV_ENC_INPUT_PTR      g_mapped[POOL] = {};
static NV_ENC_OUTPUT_PTR     g_bs[POOL] = {};
static HANDLE                g_ev[POOL] = {};
static HANDLE                g_evEos = nullptr;
static int64_t               g_submitQpc[POOL] = {};
static HANDLE                g_semWork = nullptr;    // one count per submitted frame
static HANDLE                g_evSlot = nullptr;     // signalled when a slot is released
static uint32_t              g_driverNvencVer = 0;

static void nvcheck(NVENCSTATUS st, const char* what) {
    if (st == NV_ENC_SUCCESS) return;
    const char* detail = (g_enc && g_nv.nvEncGetLastErrorString) ? g_nv.nvEncGetLastErrorString(g_enc) : "";
    fatal("NVENC: %s failed (status %d) %s", what, (int)st, detail ? detail : "");
}

static void initEncoderMf() {
    char err[200] = "";
    bool av1 = g_cfg.codec == 1;
    if (!mfe::init(g_dev, g_adapterLuid, g_encW, g_encH, g_cfg.fps, (uint32_t)g_cfg.bitrateMbps * 1000, (uint32_t)g_cfg.maxrateMbps * 1000,
                   av1, g_nv12, POOL, err, sizeof err)) {
        if (!av1) fatal("The Windows video encoder could not start: %s.", err);
        logf("note: no Windows hardware AV1 encoder here (%s) - recording HEVC instead\n", err);
        g_cfg.codec = 0;
        av1 = false;
        if (!g_cfg.bitrateSet) papyrusTier((uint64_t)g_encW * g_encH, g_cfg.fps, &g_cfg.bitrateMbps, &g_cfg.maxrateMbps);
        if (!mfe::init(g_dev, g_adapterLuid, g_encW, g_encH, g_cfg.fps, (uint32_t)g_cfg.bitrateMbps * 1000, (uint32_t)g_cfg.maxrateMbps * 1000,
                       false, g_nv12, POOL, err, sizeof err))
            fatal("The Windows video encoder could not start: %s.", err);
    }
    g_ps.av1 = av1;
    logf("Encoder: Windows hardware encoder \"%s\"\n", mfe::s.name);
    g_semWork = CreateSemaphoreW(nullptr, 0, 0x7fffffff, nullptr);
    g_evSlot = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

static void initEncoder() {
    if (g_useMf) { initEncoderMf(); return; }
    HMODULE dll = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) fatal("nvEncodeAPI64.dll not found. Install or update the NVIDIA graphics driver (version 570 or newer).");
    typedef NVENCSTATUS (NVENCAPI *GetMax_t)(uint32_t*);
    typedef NVENCSTATUS (NVENCAPI *Create_t)(NV_ENCODE_API_FUNCTION_LIST*);
    auto getMax = (GetMax_t)(void*)GetProcAddress(dll, "NvEncodeAPIGetMaxSupportedVersion");
    auto create = (Create_t)(void*)GetProcAddress(dll, "NvEncodeAPICreateInstance");
    if (!getMax || !create) fatal("The NVIDIA encoder library is too old. Update the NVIDIA driver (570 or newer).");
    getMax(&g_driverNvencVer);
    const uint32_t need = (NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION;
    if (g_driverNvencVer < need)
        fatal("The NVIDIA driver supports NVENC API %u.%u but Papyrus needs %d.%d. Update the NVIDIA driver to 570 or newer.",
              g_driverNvencVer >> 4, g_driverNvencVer & 0xF, NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION);
    g_nv.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    nvcheck(create(&g_nv), "NvEncodeAPICreateInstance");

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
    open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open.device = g_dev;
    open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
    open.apiVersion = NVENCAPI_VERSION;
    NVENCSTATUS st = g_nv.nvEncOpenEncodeSessionEx(&open, &g_enc);
    if (st != NV_ENC_SUCCESS) {
        g_enc = nullptr;
        fatal("NVENC could not open an encode session (status %d). Another recorder may be using every NVENC session, "
              "or the driver needs updating.", (int)st);
    }

    GUID codec = g_cfg.codec == 1 ? NV_ENC_CODEC_AV1_GUID : NV_ENC_CODEC_HEVC_GUID;
    auto cap = [&codec](NV_ENC_CAPS c) {
        NV_ENC_CAPS_PARAM p{};
        p.version = NV_ENC_CAPS_PARAM_VER;
        p.capsToQuery = c;
        int v = 0;
        g_nv.nvEncGetEncodeCaps(g_enc, codec, &p, &v);
        return v;
    };
    int maxW = cap(NV_ENC_CAPS_WIDTH_MAX), maxH = cap(NV_ENC_CAPS_HEIGHT_MAX);
    if (g_cfg.codec == 1 && (maxW == 0 || (int)g_encW > maxW || (int)g_encH > maxH)) {
        logf("note: this graphics card cannot encode AV1 at %ux%u - recording HEVC instead\n", g_encW, g_encH);
        g_cfg.codec = 0;
        codec = NV_ENC_CODEC_HEVC_GUID;
        if (!g_cfg.bitrateSet) papyrusTier((uint64_t)g_encW * g_encH, g_cfg.fps, &g_cfg.bitrateMbps, &g_cfg.maxrateMbps);   // undo the AV1 discount
        maxW = cap(NV_ENC_CAPS_WIDTH_MAX); maxH = cap(NV_ENC_CAPS_HEIGHT_MAX);
    }
    const bool av1 = g_cfg.codec == 1;
    g_ps.av1 = av1;
    if (maxW == 0) fatal("This NVIDIA card does not support HEVC encoding.");
    if ((int)g_encW > maxW || (int)g_encH > maxH)
        fatal("This card's %s encoder is limited to %dx%d, the screen is %ux%u.", av1 ? "AV1" : "HEVC", maxW, maxH, g_encW, g_encH);
    g_async = cap(NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT) != 0;

    const GUID preset = g_cfg.preset <= 3 ? NV_ENC_PRESET_P3_GUID : g_cfg.preset == 4 ? NV_ENC_PRESET_P4_GUID : NV_ENC_PRESET_P5_GUID;
    static NV_ENC_PRESET_CONFIG pc;      // large structs: keep them off the stack
    static NV_ENC_CONFIG cfg;
    memset(&pc, 0, sizeof pc);
    pc.version = NV_ENC_PRESET_CONFIG_VER;
    pc.presetCfg.version = NV_ENC_CONFIG_VER;
    nvcheck(g_nv.nvEncGetEncodePresetConfigEx(g_enc, codec, preset, NV_ENC_TUNING_INFO_HIGH_QUALITY, &pc),
            "GetEncodePresetConfigEx");
    cfg = pc.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.profileGUID = av1 ? NV_ENC_AV1_PROFILE_MAIN_GUID : NV_ENC_HEVC_PROFILE_MAIN_GUID;
    cfg.gopLength = (uint32_t)g_cfg.fps;               // 1-second GOP
    cfg.frameIntervalP = 1;                            // no B-frames in Milestone 1 (benchmarked in Milestone 5)
    cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_VBR;
    cfg.rcParams.averageBitRate = (uint32_t)g_cfg.bitrateMbps * 1000000u;
    cfg.rcParams.maxBitRate = (uint32_t)g_cfg.maxrateMbps * 1000000u;
    cfg.rcParams.vbvBufferSize = cfg.rcParams.maxBitRate;      // 1 second
    cfg.rcParams.vbvInitialDelay = cfg.rcParams.maxBitRate / 2;
    cfg.rcParams.enableLookahead = 0;
    cfg.rcParams.lookaheadDepth = 0;
    cfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    if (av1) {
        NV_ENC_CONFIG_AV1& a = cfg.encodeCodecConfig.av1Config;
        a.idrPeriod = cfg.gopLength;                   // every second is a keyframe with its sequence header, as with HEVC
        a.repeatSeqHdr = 1;
        a.outputAnnexBFormat = 0;                      // low-overhead OBUs, what MP4 stores
        a.level = NV_ENC_LEVEL_AV1_AUTOSELECT;
        a.tier = NV_ENC_TIER_AV1_0;
        a.chromaFormatIDC = 1;
        a.inputBitDepth = NV_ENC_BIT_DEPTH_8;
        a.outputBitDepth = NV_ENC_BIT_DEPTH_8;
        a.colorPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        a.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        a.matrixCoefficients = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        a.colorRange = 0;
    }
    NV_ENC_CONFIG_HEVC& h = cfg.encodeCodecConfig.hevcConfig;
    if (!av1) {
    h.idrPeriod = cfg.gopLength;                       // every GOP starts with an IDR: any second is a valid clip start
    h.repeatSPSPPS = 1;
    h.tier = NV_ENC_TIER_HEVC_HIGH;
    h.level = NV_ENC_LEVEL_AUTOSELECT;
    h.chromaFormatIDC = 1;
    h.hevcVUIParameters.videoSignalTypePresentFlag = 1;
    h.hevcVUIParameters.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
    h.hevcVUIParameters.videoFullRangeFlag = 0;
    h.hevcVUIParameters.colourDescriptionPresentFlag = 1;
    h.hevcVUIParameters.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
    h.hevcVUIParameters.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
    h.hevcVUIParameters.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    }

    NV_ENC_INITIALIZE_PARAMS ip{};
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codec;
    ip.presetGUID = preset;
    ip.tuningInfo = NV_ENC_TUNING_INFO_HIGH_QUALITY;
    ip.encodeWidth = g_encW;   ip.encodeHeight = g_encH;
    ip.darWidth = g_encW;      ip.darHeight = g_encH;
    ip.maxEncodeWidth = g_encW; ip.maxEncodeHeight = g_encH;
    ip.frameRateNum = (uint32_t)g_cfg.fps; ip.frameRateDen = 1;
    ip.enablePTD = 1;
    ip.enableEncodeAsync = g_async ? 1 : 0;
    ip.encodeConfig = &cfg;
    st = g_nv.nvEncInitializeEncoder(g_enc, &ip);
    if (st != NV_ENC_SUCCESS) {
        const char* detail = g_nv.nvEncGetLastErrorString ? g_nv.nvEncGetLastErrorString(g_enc) : "";
        fatal("NVENC refused %ux%u at %d fps %s (status %d) %s", g_encW, g_encH, g_cfg.fps, av1 ? "AV1" : "HEVC", (int)st, detail ? detail : "");
    }

    for (int i = 0; i < POOL; i++) {
        NV_ENC_REGISTER_RESOURCE rr{};
        rr.version = NV_ENC_REGISTER_RESOURCE_VER;
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        rr.width = g_encW; rr.height = g_encH; rr.pitch = 0;
        rr.resourceToRegister = g_nv12[i];
        rr.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
        rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        nvcheck(g_nv.nvEncRegisterResource(g_enc, &rr), "RegisterResource");
        g_reg[i] = rr.registeredResource;

        NV_ENC_CREATE_BITSTREAM_BUFFER cb{};
        cb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        nvcheck(g_nv.nvEncCreateBitstreamBuffer(g_enc, &cb), "CreateBitstreamBuffer");
        g_bs[i] = cb.bitstreamBuffer;

        if (g_async) {
            g_ev[i] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            NV_ENC_EVENT_PARAMS ep{};
            ep.version = NV_ENC_EVENT_PARAMS_VER;
            ep.completionEvent = g_ev[i];
            nvcheck(g_nv.nvEncRegisterAsyncEvent(g_enc, &ep), "RegisterAsyncEvent");
        }
    }
    if (g_async) {
        g_evEos = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        NV_ENC_EVENT_PARAMS ep{};
        ep.version = NV_ENC_EVENT_PARAMS_VER;
        ep.completionEvent = g_evEos;
        nvcheck(g_nv.nvEncRegisterAsyncEvent(g_enc, &ep), "RegisterAsyncEvent");
    }
    g_semWork = CreateSemaphoreW(nullptr, 0, 0x7fffffff, nullptr);
    g_evSlot = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

// One encoded frame from either encoder: into the replay buffer (or the file), with the statistics.
static void deliverVideo(const uint8_t* pkt, uint32_t size, bool isKey, int64_t pts, int64_t submitQpc) {
    const int64_t dt = qpc() - submitQpc;
    a_encTicksSum.fetch_add(dt);
    a_encTicksTotal.fetch_add(dt);
    if (dt > a_encTicksMax.load()) a_encTicksMax.store(dt);
    if (dt > a_encTicksMaxAll.load()) a_encTicksMaxAll.store(dt);
    if (g_cfg.replay) {
        EnterCriticalSection(&g_replayLock);
        g_replay.beginPacket();
        videoToSample(pkt, size, g_ps, [](const uint8_t* d, uint32_t n) { g_replay.write(d, n); });
        g_replay.endPacket(isKey, pts, 0, (int64_t)((double)submitQpc * 1e7 / (double)g_qpf));
        LeaveCriticalSection(&g_replayLock);
    } else if (!g_cfg.discard) {
        if (g_cfg.raw) g_ring.push(pkt, size);
        else {
            const uint32_t sz = videoToSample(pkt, size, g_ps, [](const uint8_t* d, uint32_t n) { g_ring.push(d, n); });
            g_mp4.addIndexed(sz, isKey);
        }
    }
    a_bytes.fetch_add(size);
    if (isKey) a_keyframes++;
}

static void mfPacket(const uint8_t* data, uint32_t size, bool key, int64_t frame) {
    const bool isKey = key || (g_ps.av1 && av1::sampleHasSeqHeader(data, size));
    deliverVideo(data, size, isKey, frame, g_submitQpc[frame % POOL]);
    a_completed++;
    SetEvent(g_evSlot);
}

// Encoder output thread: waits for each frame's completion event, copies the packet out, frees the slot.
static DWORD WINAPI outputThread(void*) {
    DWORD taskIdx = 0;
    AvSetMmThreadCharacteristicsW(L"Capture", &taskIdx);
    if (g_useMf) {                                       // the Windows encoder announces its own output
        if (!mfe::runEvents(mfPacket) && !g_outputQuit.load()) fatal("The Windows video encoder stopped working");
        return 0;
    }
    for (;;) {
        WaitForSingleObject(g_semWork, INFINITE);
        if (a_completed.load() == a_submitted.load()) {
            if (g_outputQuit.load()) break;
            continue;
        }
        const int idx = (int)(a_completed.load() % POOL);
        if (g_async && WaitForSingleObject(g_ev[idx], 10000) != WAIT_OBJECT_0)
            fatal("NVENC did not finish a frame within 10 seconds");
        NV_ENC_LOCK_BITSTREAM lb{};
        lb.version = NV_ENC_LOCK_BITSTREAM_VER;
        lb.outputBitstream = g_bs[idx];
        lb.doNotWait = 0;
        nvcheck(g_nv.nvEncLockBitstream(g_enc, &lb), "LockBitstream");
        const uint8_t* pkt = (const uint8_t*)lb.bitstreamBufferPtr;
        const bool isKey = lb.pictureType == NV_ENC_PIC_TYPE_IDR ||
                           (g_ps.av1 && av1::sampleHasSeqHeader(pkt, lb.bitstreamSizeInBytes));   // AV1 keyframes carry the sequence header
        deliverVideo(pkt, lb.bitstreamSizeInBytes, isKey, (int64_t)lb.outputTimeStamp, g_submitQpc[idx]);
        nvcheck(g_nv.nvEncUnlockBitstream(g_enc, g_bs[idx]), "UnlockBitstream");
        nvcheck(g_nv.nvEncUnmapInputResource(g_enc, g_mapped[idx]), "UnmapInputResource");
        a_completed++;
        SetEvent(g_evSlot);
    }
    return 0;
}

// ----------------------------------------------------------------------------------------------
// Capture + pacing thread: one encoder submission per tick of a QPC clock, exactly fps per second.
// ----------------------------------------------------------------------------------------------
static HANDLE g_timer = nullptr;

static void waitUntil(int64_t due) {
    for (;;) {
        const int64_t rem = due - qpc();
        if (rem <= 0) return;
        const int64_t rem100ns = rem * 10000000 / g_qpf;
        if (rem100ns < 500) return;                       // within 50 microseconds: close enough, do not spin
        LARGE_INTEGER li;
        li.QuadPart = -rem100ns;
        SetWaitableTimer(g_timer, &li, 0, nullptr, nullptr, FALSE);
        WaitForSingleObject(g_timer, 1000);
    }
}

static DWORD WINAPI captureThread(void*) {
    DWORD taskIdx = 0;
    AvSetMmThreadCharacteristicsW(L"Capture", &taskIdx);

    // Wait for the very first frame so the clock starts on real content
    wgc::IDirect3D11CaptureFrame* held = nullptr;
    ID3D11VideoProcessorInputView* heldView = nullptr;
    RECT srcRect{ 0, 0, (LONG)g_srcW, (LONG)g_srcH };
    const int64_t waitStart = qpc();
    while (!held && !g_stop.load()) {
        g_pool->TryGetNextFrame(&held);
        if (held) break;
        if (!g_cfg.window && qpcMs(qpc() - waitStart) > 2000.0)     // a game that is minimised sends nothing: just wait
            fatal("Windows Graphics Capture delivered no frame for 2 seconds. (The DXGI Desktop Duplication fallback "
                  "is planned for a later milestone - please report this.)");
        Sleep(1);
    }
    auto bindHeld = [&]() {
        IInspectable* surf = nullptr;
        hrcheck(held->get_Surface(&surf), "CaptureFrame.Surface");
        wgc::IDirect3DDxgiInterfaceAccess* acc = nullptr;
        hrcheck(surf->QueryInterface(wgc::IID_IDirect3DDxgiInterfaceAccess, (void**)&acc), "Get IDirect3DDxgiInterfaceAccess");
        ID3D11Texture2D* tex = nullptr;
        hrcheck(acc->GetInterface(__uuidof(ID3D11Texture2D), (void**)&tex), "Get frame texture");
        heldView = inputViewFor(tex);
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        tex->Release(); acc->Release(); surf->Release();
        // A game window can change size (resolution change). Use only the part of the texture with picture in it,
        // scaled to the clip's size, and resize the frame pool so the next frames fit.
        wgc::SizeInt32 cs{};
        if (SUCCEEDED(held->get_ContentSize(&cs)) && cs.Width > 0 && cs.Height > 0) {
            if (cs.Width != g_poolSize.Width || cs.Height != g_poolSize.Height) {
                if (SUCCEEDED(g_pool->Recreate(g_rtDevice, wgc::PixelFormat_B8G8R8A8UIntNormalized, 4, cs))) {
                    logf("  [capture] game window is now %dx%d\n", cs.Width, cs.Height);
                    g_poolSize = cs;
                }
            }
            const LONG w = cs.Width < (INT32)td.Width ? cs.Width : (LONG)td.Width;
            const LONG h = cs.Height < (INT32)td.Height ? cs.Height : (LONG)td.Height;
            if (w != srcRect.right || h != srcRect.bottom) {
                srcRect = RECT{ 0, 0, w, h };
                g_vctx->VideoProcessorSetStreamSourceRect(g_vp, 0, TRUE, &srcRect);
            }
        }
    };
    if (held) bindHeld();

    const uint64_t total = (g_cfg.replay && !g_cfg.secondsSet) ? ~0ull : (uint64_t)g_cfg.seconds * (uint64_t)g_cfg.fps;
    const int64_t  t0 = qpc();
    const int64_t  halfInterval = g_qpf / (g_cfg.fps * 2);
    bool first = true;
    wgc::IDirect3D11CaptureFrame* pending[2] = {};
    int nPending = 0;
    bool resumeIdr = false;
    uint64_t framesSubmitted = 0;                        // clip timeline: counts encoded frames, so a pause leaves no gap

    for (uint64_t k = 0; k < total && !g_stop.load(); k++) {
        const int64_t due = t0 + (int64_t)(k * (uint64_t)g_qpf / (uint64_t)g_cfg.fps);
        waitUntil(due);
        const int64_t late = qpc() - due;
        if (late > a_lateMaxTicks.load()) a_lateMaxTicks.store(late);
        if (late > halfInterval) a_lateTicks++;
        if (late > g_qpf / 2) {                            // more than 0.5 s behind: give up on those ticks
            const uint64_t skip = (uint64_t)late * (uint64_t)g_cfg.fps / (uint64_t)g_qpf;
            a_droppedTicks.fetch_add(skip);
            k += skip;
            if (k >= total) break;
        }

        // Collect frames that arrived since the last tick into a tiny queue (at most 2 waiting).
        // Frames often arrive in uneven bursts (two in one tick, none in the next). Showing the older one now
        // and the newer one next tick keeps every unique frame and avoids a repeat. If the game is simply
        // faster than the recording, the oldest waiting frame is the one that gets skipped.
        for (;;) {
            wgc::IDirect3D11CaptureFrame* f = nullptr;
            g_pool->TryGetNextFrame(&f);
            if (!f) break;
            if (nPending == 2) { closeFrame(pending[0]); pending[0] = pending[1]; nPending = 1; a_srcSkipped++; }
            pending[nPending++] = f;
        }
        // Paused by the control window (no fullscreen app in front): keep the capture fresh but encode nothing.
        // The buffer keeps what it has; the first frame after the pause is a keyframe so the cut is clean.
        if (g_evPause && WaitForSingleObject(g_evPause, 0) == WAIT_OBJECT_0) { resumeIdr = true; continue; }
        if (nPending) {
            closeFrame(held);
            held = pending[0];
            pending[0] = pending[1];
            nPending--;
            bindHeld();
            a_newFrames++;
        } else if (first) {
            a_newFrames++;                                 // the frame we waited for above
        } else {
            a_repeats++;                                   // nothing changed on screen: repeat the last picture
        }
        first = false;

        if (g_forceKey.exchange(false)) resumeIdr = true;

        // Wait for a free slot (only happens if the encoder falls behind)
        while (a_submitted.load() - a_completed.load() >= POOL) {
            a_slotStalls++;
            WaitForSingleObject(g_evSlot, 2);
        }
        const int idx = (int)(a_submitted.load() % POOL);

        // GPU colour conversion BGRA -> NV12 straight into the texture NVENC reads
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = heldView;
        HRESULT hr = g_vctx->VideoProcessorBlt(g_vp, g_nv12View[idx], 0, 1, &stream);
        if (FAILED(hr)) fatal("GPU colour conversion failed (HRESULT 0x%08lX)", (unsigned long)hr);

        if (g_useMf) {
            g_submitQpc[idx] = qpc();
            if (!mfe::submit(idx, (int64_t)framesSubmitted++, resumeIdr)) fatal("The Windows video encoder stopped taking frames");
            resumeIdr = false;
            a_submitted++;
            continue;
        }

        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = g_reg[idx];
        nvcheck(g_nv.nvEncMapInputResource(g_enc, &map), "MapInputResource");
        g_mapped[idx] = map.mappedResource;

        static NV_ENC_PIC_PARAMS pp;
        memset(&pp, 0, sizeof pp);
        pp.version = NV_ENC_PIC_PARAMS_VER;
        pp.inputWidth = g_encW;  pp.inputHeight = g_encH;  pp.inputPitch = g_encW;
        pp.inputBuffer = map.mappedResource;
        pp.bufferFmt = map.mappedBufferFmt;
        pp.outputBitstream = g_bs[idx];
        pp.completionEvent = g_async ? g_ev[idx] : nullptr;
        pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pp.inputTimeStamp = framesSubmitted++;
        pp.inputDuration = 1;
        if (resumeIdr) { pp.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR; resumeIdr = false; }
        g_submitQpc[idx] = qpc();
        NVENCSTATUS st = g_nv.nvEncEncodePicture(g_enc, &pp);
        if (st != NV_ENC_SUCCESS && st != NV_ENC_ERR_NEED_MORE_INPUT) nvcheck(st, "EncodePicture");
        a_submitted++;
        ReleaseSemaphore(g_semWork, 1, nullptr);
    }
    if (held) closeFrame(held);
    for (int i = 0; i < nPending; i++) closeFrame(pending[i]);
    g_captureDone.store(true);
    return 0;
}

// ----------------------------------------------------------------------------------------------
// Diagnostics: CPU, RAM, NVENC load (NVML), per-process GPU engine load (same counters Task Manager uses)
// ----------------------------------------------------------------------------------------------
struct MemCountersEx2 {
    PROCESS_MEMORY_COUNTERS_EX ex;
    ULONG64 PrivateWorkingSetSize;
    ULONG64 SharedCommitUsage;
};
static double privateWorkingSetMb(bool* exact) {
    MemCountersEx2 m{};
    m.ex.cb = sizeof m;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m)) {
        *exact = true;
        return (double)m.PrivateWorkingSetSize / 1048576.0;
    }
    PROCESS_MEMORY_COUNTERS_EX e{};
    e.cb = sizeof e;
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&e, sizeof e);
    *exact = false;
    return (double)e.WorkingSetSize / 1048576.0;
}

static int64_t processCpu100ns() {
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return (int64_t)(((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) +
           (int64_t)(((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime);
}

// NVML (ships with the NVIDIA driver) - whole-card encoder load
typedef int (*nvmlInit_t)();
typedef int (*nvmlHandle_t)(unsigned, void**);
typedef int (*nvmlEncUtil_t)(void*, unsigned*, unsigned*);
static nvmlEncUtil_t g_nvmlEncUtil = nullptr;
static void* g_nvmlDev = nullptr;
static void initNvml() {
    HMODULE m = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return;
    auto init = (nvmlInit_t)(void*)GetProcAddress(m, "nvmlInit_v2");
    auto handle = (nvmlHandle_t)(void*)GetProcAddress(m, "nvmlDeviceGetHandleByIndex_v2");
    auto enc = (nvmlEncUtil_t)(void*)GetProcAddress(m, "nvmlDeviceGetEncoderUtilization");
    if (!init || !handle || !enc) return;
    if (init() != 0) return;
    if (handle(0, &g_nvmlDev) != 0) return;
    g_nvmlEncUtil = enc;
}
static int nvencUtil() {
    if (!g_nvmlEncUtil) return -1;
    unsigned util = 0, period = 0;
    return g_nvmlEncUtil(g_nvmlDev, &util, &period) == 0 ? (int)util : -1;
}

// "GPU Engine" performance counters, filtered to our own process
static PDH_HQUERY   g_pdhQuery = nullptr;
static PDH_HCOUNTER g_pdhCounter = nullptr;
static uint8_t*     g_pdhBuf = nullptr;
static const DWORD  g_pdhBufSize = 1u << 20;
static wchar_t      g_pidPrefix[32];
static void initGpuCounters() {
    swprintf(g_pidPrefix, 32, L"pid_%lu_", GetCurrentProcessId());
    if (PdhOpenQueryW(nullptr, 0, &g_pdhQuery) != ERROR_SUCCESS) { g_pdhQuery = nullptr; return; }
    if (PdhAddEnglishCounterW(g_pdhQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &g_pdhCounter) != ERROR_SUCCESS) {
        PdhCloseQuery(g_pdhQuery); g_pdhQuery = nullptr; return;
    }
    g_pdhBuf = (uint8_t*)VirtualAlloc(nullptr, g_pdhBufSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    PdhCollectQueryData(g_pdhQuery);
}
static bool gpuEngineUsage(double* threeD, double* videoEncode, double* other) {
    *threeD = *videoEncode = *other = 0;
    if (!g_pdhQuery || !g_pdhBuf) return false;
    if (PdhCollectQueryData(g_pdhQuery) != ERROR_SUCCESS) return false;
    DWORD size = g_pdhBufSize, count = 0;
    auto items = (PDH_FMT_COUNTERVALUE_ITEM_W*)g_pdhBuf;
    if (PdhGetFormattedCounterArrayW(g_pdhCounter, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS) return false;
    for (DWORD i = 0; i < count; i++) {
        if (!items[i].szName || !wcsstr(items[i].szName, g_pidPrefix)) continue;
        const double v = items[i].FmtValue.doubleValue;
        if (wcsstr(items[i].szName, L"engtype_3D")) *threeD += v;
        else if (wcsstr(items[i].szName, L"engtype_VideoEncode")) *videoEncode += v;
        else *other += v;
    }
    return true;
}

// ----------------------------------------------------------------------------------------------
// main
// ----------------------------------------------------------------------------------------------
// Releases everything initEncoder() created, so the NVENC session is freed immediately.
static void destroyEncoder() {
    if (g_useMf) {
        mfe::release();
        CloseHandle(g_semWork);
        CloseHandle(g_evSlot);
        return;
    }
    for (int i = 0; i < POOL; i++) {
        g_nv.nvEncUnregisterResource(g_enc, g_reg[i]);
        g_nv.nvEncDestroyBitstreamBuffer(g_enc, g_bs[i]);
        if (g_async) {
            NV_ENC_EVENT_PARAMS ep{};
            ep.version = NV_ENC_EVENT_PARAMS_VER;
            ep.completionEvent = g_ev[i];
            g_nv.nvEncUnregisterAsyncEvent(g_enc, &ep);
            CloseHandle(g_ev[i]);
            g_ev[i] = nullptr;
        }
    }
    if (g_async) {
        NV_ENC_EVENT_PARAMS ep{};
        ep.version = NV_ENC_EVENT_PARAMS_VER;
        ep.completionEvent = g_evEos;
        g_nv.nvEncUnregisterAsyncEvent(g_enc, &ep);
        CloseHandle(g_evEos);
        g_evEos = nullptr;
    }
    g_nv.nvEncDestroyEncoder(g_enc);
    g_enc = nullptr;
    CloseHandle(g_semWork);
    CloseHandle(g_evSlot);
}

// ----------------------------------------------------------------------------------------------
// Synthetic 4K benchmark: generated 3840x2160 pictures -> GPU colour conversion -> NVENC, as fast as it will go.
// Measures how long the conversion + encode really takes per frame at each preset, with no capture involved,
// so it works on a monitor of any resolution.
// ----------------------------------------------------------------------------------------------
static void runBench4k() {
    if (g_useMf) fatal("The 4K benchmark measures NVENC only. Run it on an NVIDIA card with --encoder nvenc.");
    enum { NSRC = 4, FRAMES = 720, WARMUP = 120 };
    const uint32_t W = g_encW, H = g_encH;

    // Moving test pictures (gradient + checkerboard + fine noise), uploaded once before any timing starts
    ID3D11VideoProcessorInputView* srcView[NSRC] = {};
    uint32_t* px = (uint32_t*)VirtualAlloc(nullptr, (SIZE_T)W * H * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!px) fatal("Could not allocate the benchmark picture");
    for (uint32_t y = 0; y < H; y++) {
        uint32_t* row = px + (size_t)y * W;
        for (uint32_t x = 0; x < W; x++) {
            const uint32_t n = (((x * 73856093u) ^ (y * 19349663u)) >> 13) & 31;
            const uint32_t r = (x * 200 / W + n) & 255;
            const uint32_t g = (y * 200 / H + n) & 255;
            const uint32_t b = ((((x >> 6) + (y >> 6)) & 1) ? 170u : 40u) + n;
            row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    ID3D11Texture2D* first = nullptr;
    for (int j = 0; j < NSRC; j++) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = px; init.SysMemPitch = W * 4;
        ID3D11Texture2D* tex = nullptr;
        hrcheck(g_dev->CreateTexture2D(&td, j == 0 ? &init : nullptr, &tex), "Create benchmark texture");
        if (j == 0) { first = tex; first->AddRef(); }
        else {
            // the same picture scrolled sideways by 12 px per step, copied GPU-to-GPU (keeps system RAM out of it)
            const UINT shift = (UINT)j * 12;
            D3D11_BOX a{ shift, 0, 0, W, H, 1 }, b{ 0, 0, 0, shift, H, 1 };
            g_ctx->CopySubresourceRegion(tex, 0, 0, 0, 0, first, 0, &a);
            g_ctx->CopySubresourceRegion(tex, 0, W - shift, 0, 0, first, 0, &b);
        }
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
        iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        hrcheck(g_vdev->CreateVideoProcessorInputView(tex, g_vpEnum, &iv, &srcView[j]), "Create benchmark input view");
        tex->Release();
    }
    first->Release();
    VirtualFree(px, 0, MEM_RELEASE);
    g_ctx->Flush();

    const double budgetMs = 1000.0 / g_cfg.fps;
    logf("  Graphics card : %ls\n", g_adapterName);
    logf("  Test          : %d synthetic %ux%u frames per preset (first %d not timed), HEVC 8-bit, VBR %d/%d Mbps, no B-frames\n",
         FRAMES, W, H, WARMUP, g_cfg.bitrateMbps, g_cfg.maxrateMbps);
    logf("  Target        : %d fps = %.2f ms per frame; budget is 70%% of that = %.2f ms\n\n", g_cfg.fps, budgetMs, budgetMs * 0.7);
    logf("  preset | ms per frame | max fps | %% of frame time | Mbps  | RAM MB | result\n");

    double ms[6] = {};
    bool ok[6] = {};
    static NV_ENC_PIC_PARAMS pp;
    for (int preset = 3; preset <= 5 && !g_stop.load(); preset++) {
        g_cfg.preset = preset;
        initEncoder();
        uint64_t submitted = 0, completed = 0, bytes = 0;
        int64_t t0 = 0;
        auto complete = [&]() {
            const int idx = (int)(completed % POOL);
            if (g_async && WaitForSingleObject(g_ev[idx], 10000) != WAIT_OBJECT_0) fatal("NVENC did not finish a frame within 10 seconds");
            NV_ENC_LOCK_BITSTREAM lb{};
            lb.version = NV_ENC_LOCK_BITSTREAM_VER;
            lb.outputBitstream = g_bs[idx];
            nvcheck(g_nv.nvEncLockBitstream(g_enc, &lb), "LockBitstream");
            if (completed >= WARMUP) bytes += lb.bitstreamSizeInBytes;
            nvcheck(g_nv.nvEncUnlockBitstream(g_enc, g_bs[idx]), "UnlockBitstream");
            nvcheck(g_nv.nvEncUnmapInputResource(g_enc, g_mapped[idx]), "UnmapInputResource");
            completed++;
            if (completed == WARMUP) t0 = qpc();
        };
        for (uint64_t k = 0; k < FRAMES; k++) {
            while (submitted - completed >= POOL) complete();
            const int idx = (int)(submitted % POOL);
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = srcView[k % NSRC];
            hrcheck(g_vctx->VideoProcessorBlt(g_vp, g_nv12View[idx], 0, 1, &stream), "GPU colour conversion");
            NV_ENC_MAP_INPUT_RESOURCE map{};
            map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
            map.registeredResource = g_reg[idx];
            nvcheck(g_nv.nvEncMapInputResource(g_enc, &map), "MapInputResource");
            g_mapped[idx] = map.mappedResource;
            memset(&pp, 0, sizeof pp);
            pp.version = NV_ENC_PIC_PARAMS_VER;
            pp.inputWidth = W; pp.inputHeight = H; pp.inputPitch = W;
            pp.inputBuffer = map.mappedResource;
            pp.bufferFmt = map.mappedBufferFmt;
            pp.outputBitstream = g_bs[idx];
            pp.completionEvent = g_async ? g_ev[idx] : nullptr;
            pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            pp.inputTimeStamp = k;
            pp.inputDuration = 1;
            nvcheck(g_nv.nvEncEncodePicture(g_enc, &pp), "EncodePicture");
            submitted++;
        }
        while (completed < submitted) complete();
        const int64_t t1 = qpc();
        memset(&pp, 0, sizeof pp);
        pp.version = NV_ENC_PIC_PARAMS_VER;
        pp.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
        pp.completionEvent = g_async ? g_evEos : nullptr;
        g_nv.nvEncEncodePicture(g_enc, &pp);
        if (g_async) WaitForSingleObject(g_evEos, 1000);
        bool exact = true;
        const double ram = privateWorkingSetMb(&exact);
        destroyEncoder();

        const int timed = FRAMES - WARMUP;
        ms[preset] = qpcMs(t1 - t0) / timed;
        ok[preset] = ms[preset] < budgetMs * 0.7;
        logf("    P%d   | %12.2f | %7.1f | %14.0f%% | %5.1f | %6.1f | %s\n", preset, ms[preset], 1000.0 / ms[preset],
             ms[preset] / budgetMs * 100.0, (double)bytes * 8.0 / 1e6 / ((double)timed / g_cfg.fps), ram,
             ok[preset] ? "PASS" : ms[preset] < budgetMs ? "keeps up, but under the 30% safety margin" : "FAIL - cannot reach the target fps");
        Sleep(300);
    }

    int pick = 0;
    for (int p = 5; p >= 3; p--) if (ok[p]) { pick = p; break; }
    logf("\n================ Papyrus 4K benchmark result ================\n");
    if (pick) logf("  Best preset inside the budget for %ux%u @ %d fps: P%d (%.2f ms per frame)\n", W, H, g_cfg.fps, pick, ms[pick]);
    else if (ms[3] > 0 && ms[3] < budgetMs)
        logf("  No preset fits the 70%% budget. P3 keeps up at %.2f ms per frame (%.0f%% of the frame time) with little margin.\n",
             ms[3], ms[3] / budgetMs * 100.0);
    else logf("  No preset reaches %d fps at %ux%u on this card.\n", g_cfg.fps, W, H);
    logf("  Note: these are generated pictures with the encoder working flat out. A running game shares the GPU,\n"
         "        so real recordings will be somewhat slower than this.\n");
    logf("=============================================================\n");
}

// Quality ladder (docs/SPEC.md section 8) and preset choice, used when the user did not set them by hand.
static void applyAutoTier() {
    const uint64_t px = (uint64_t)g_encW * g_encH;
    if (!g_cfg.bitrateSet) {
        papyrusTier(px, g_cfg.fps, &g_cfg.bitrateMbps, &g_cfg.maxrateMbps);
        if (g_cfg.codec == 1) {                          // AV1 looks the same at about 70 % of the HEVC bitrate
            g_cfg.bitrateMbps = g_cfg.bitrateMbps * 7 / 10 > 1 ? g_cfg.bitrateMbps * 7 / 10 : 1;
            g_cfg.maxrateMbps = g_cfg.maxrateMbps * 7 / 10 > 1 ? g_cfg.maxrateMbps * 7 / 10 : 1;
        }
    }
    // Measured on an RTX 5070: above 1440p120 only P3 leaves the 30 % safety margin (see the 4K benchmark).
    if (g_cfg.preset == 0) g_cfg.preset = (px * (uint64_t)g_cfg.fps > 2560ull * 1440 * 120 * 12 / 10) ? 3 : 4;
}

#ifdef PAPYRUS_TEST_FEED
// Test builds only (never shipped): instead of the screen and the graphics card, plays a raw HEVC file (640x360, 60 fps,
// one slice per frame) into the pipeline in real time, so everything after the encoder can be checked on a PC without one.
static DWORD WINAPI feedThread(void*) {
    wchar_t path[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"PAPYRUS_FEED", path, MAX_PATH);
    FILE* f = _wfopen(path, L"rb");
    if (!f) fatal("test feed not found");
    std::vector<uint8_t> d(16u << 20);
    d.resize(fread(d.data(), 1, d.size(), f));
    fclose(f);
    std::vector<uint32_t> at;
    uint32_t after = 0, pos = 0, start = 0;
    while (hevcFindStartCode(d.data(), (uint32_t)d.size(), pos, &after, &start)) { at.push_back(start); pos = after; }
    at.push_back((uint32_t)d.size());
    const int64_t t0 = qpc();
    for (uint64_t n = 0; !g_stop.load();) {
        uint32_t au = 0;
        for (size_t i = 0; i + 1 < at.size() && !g_stop.load(); i++) {
            uint32_t s = at[i];
            while (!d[s]) s++;
            const int type = (d[s + 1] >> 1) & 0x3F;
            if (type >= 32) continue;                    // parameter sets belong to the frame after them
            waitUntil(t0 + (int64_t)(n * (uint64_t)g_qpf / (uint64_t)g_cfg.fps));
            a_submitted++;
            deliverVideo(d.data() + at[au], at[i + 1] - at[au], type >= 16 && type <= 21, (int64_t)n, qpc());
            a_completed++;
            au = (uint32_t)i + 1;
            n++;
        }
    }
    g_captureDone.store(true);
    return 0;
}
#endif

// "alt+f10", "ctrl+shift+f9", "ctrl+alt+s" ...
static bool parseHotkey(const wchar_t* text) {
    wchar_t buf[48];
    wcsncpy(buf, text, 47); buf[47] = 0;
    UINT mods = 0, vk = 0;
    wchar_t pretty[48] = L"";
    wchar_t* ctx = nullptr;
    for (wchar_t* tok = wcstok(buf, L"+", &ctx); tok; tok = wcstok(nullptr, L"+", &ctx)) {
        if (!_wcsicmp(tok, L"ctrl") || !_wcsicmp(tok, L"control")) { mods |= MOD_CONTROL; wcscat(pretty, L"Ctrl+"); }
        else if (!_wcsicmp(tok, L"alt")) { mods |= MOD_ALT; wcscat(pretty, L"Alt+"); }
        else if (!_wcsicmp(tok, L"shift")) { mods |= MOD_SHIFT; wcscat(pretty, L"Shift+"); }
        else if (!_wcsicmp(tok, L"win")) { mods |= MOD_WIN; wcscat(pretty, L"Win+"); }
        else if ((tok[0] == L'f' || tok[0] == L'F') && tok[1] && _wtoi(tok + 1) >= 1 && _wtoi(tok + 1) <= 24) {
            vk = VK_F1 + (UINT)_wtoi(tok + 1) - 1;
            wchar_t k[8]; swprintf(k, 8, L"F%d", _wtoi(tok + 1)); wcscat(pretty, k);
        }
        else if (tok[1] == 0 && ((tok[0] >= L'a' && tok[0] <= L'z') || (tok[0] >= L'A' && tok[0] <= L'Z') || (tok[0] >= L'0' && tok[0] <= L'9'))) {
            vk = (UINT)towupper(tok[0]);
            wchar_t k[2] = { (wchar_t)vk, 0 }; wcscat(pretty, k);
        }
        else return false;
    }
    if (!vk) return false;
    g_cfg.hkMods = mods; g_cfg.hkVk = vk;
    wcscpy(g_cfg.hkText, pretty);
    return true;
}

// Audio thread -> replay ring. Track numbers in the ring and the MP4 are 1.. for audio (0 is video).
static void audioPacket(int track, const uint8_t* data, uint32_t size, int64_t t) {
    EnterCriticalSection(&g_replayLock);
    g_replay.beginPacket();
    g_replay.write(data, size);
    g_replay.endPacket(false, 0, track + 1, t);
    LeaveCriticalSection(&g_replayLock);
}

// What to do when a clip is saved (settings.ini [papyrus] save_notify, read at every save so changes apply at once):
// 0 = nothing, 1 = sound only, 2 = pop-up only, 3 = pop-up and sound (default).
static int saveNotifyMode() {
    if (!g_settingsIni[0]) return 3;
    const int m = (int)GetPrivateProfileIntW(L"papyrus", L"save_notify", 3, g_settingsIni);
    return (m >= 0 && m <= 3) ? m : 3;
}

static void saveFeedback(bool ok, const wchar_t* detail) {
    const int mode = saveNotifyMode();
    if (mode & 2) note::loadTheme(g_settingsIni);
    const bool shown = (mode & 2) && note::show(g_monitor, ok ? L"Clip saved" : L"Clip not saved", detail, !ok);
    if ((mode & 1) || ((mode & 2) && !shown)) Beep(ok ? 1200 : 300, ok ? 80 : 150);   // no pop-up possible: beep instead
}

// --- Naming clips after what was recorded -------------------------------------------------------------------------
// "Rocket League 2026-12-15 15-11-31.mp4": the fullscreen app in front, else the game this worker records sound for,
// else any fullscreen app on the main monitor, else "Desktop". Runs once per save, never per frame.

static bool genericName(const wchar_t* s) {
    if (!s[0]) return true;
    wchar_t low[128];
    int i = 0;
    for (; s[i] && i < 127; i++) low[i] = towlower(s[i]);
    low[i] = 0;
    static const wchar_t* words[] = { L"unreal", L"shipping", L"launcher", L"client", L"engine", L"bootstrap", L"win64",
                                      L"application", L"directx", L"vulkan", L"opengl", L"executable", L"game.exe" };
    for (const wchar_t* w : words) if (wcsstr(low, w)) return true;
    return false;
}

static void trimSpaces(wchar_t* s) {
    size_t n = wcslen(s);
    while (n && (s[n - 1] == L' ' || s[n - 1] == L'.' || s[n - 1] == L'-')) s[--n] = 0;
    size_t lead = 0;
    while (s[lead] == L' ') lead++;
    if (lead) memmove(s, s + lead, (n - lead + 1) * sizeof(wchar_t));
}

// A readable name for a process: its file description ("Rocket League"), else its window title up to any " (" or
// " - ", else the exe name without "-Win64-Shipping" and the like.
static void appName(DWORD pid, HWND wnd, wchar_t* out, size_t cap) {
    out[0] = 0;
    wchar_t exe[MAX_PATH] = L"";
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        DWORD n = MAX_PATH;
        if (!QueryFullProcessImageNameW(p, 0, exe, &n)) exe[0] = 0;
        CloseHandle(p);
    }
    if (exe[0]) {
        DWORD dummy = 0;
        const DWORD size = GetFileVersionInfoSizeW(exe, &dummy);
        if (size && size < 1u << 20) {
            std::vector<uint8_t> info(size);
            if (GetFileVersionInfoW(exe, 0, size, info.data())) {
                struct Lang { WORD lang, cp; }* langs = nullptr;
                UINT len = 0;
                if (VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) && len >= sizeof(Lang)) {
                    for (const wchar_t* key : { L"FileDescription", L"ProductName" }) {
                        wchar_t q[96];
                        swprintf(q, 96, L"\\StringFileInfo\\%04x%04x\\%ls", langs[0].lang, langs[0].cp, key);
                        wchar_t* v = nullptr;
                        UINT vl = 0;
                        if (VerQueryValueW(info.data(), q, (void**)&v, &vl) && v && vl > 1) {
                            wchar_t tmp[128];
                            wcsncpy(tmp, v, 127); tmp[127] = 0;
                            trimSpaces(tmp);
                            if (!genericName(tmp)) { wcsncpy(out, tmp, cap - 1); out[cap - 1] = 0; return; }
                        }
                    }
                }
            }
        }
    }
    if (wnd) {
        wchar_t t[128] = L"";
        GetWindowTextW(wnd, t, 128);
        for (const wchar_t* cut : { L" (", L" - ", L" | ", L" \u2014 " }) if (wchar_t* c = wcsstr(t, cut)) *c = 0;
        trimSpaces(t);
        if (!genericName(t)) { wcsncpy(out, t, cap - 1); out[cap - 1] = 0; return; }
    }
    if (exe[0]) {
        const wchar_t* base = wcsrchr(exe, L'\\');
        wchar_t b[128];
        wcsncpy(b, base ? base + 1 : exe, 127); b[127] = 0;
        if (wchar_t* dot = wcsrchr(b, L'.')) *dot = 0;
        for (const wchar_t* tail : { L"-Win64-Shipping", L"-WinGDK-Shipping", L"-Shipping", L"_x64", L".x64", L"_DX12", L"_DX11" })
            if (wchar_t* c = wcsstr(b, tail)) *c = 0;
        trimSpaces(b);
        wcsncpy(out, b, cap - 1); out[cap - 1] = 0;
    }
}

struct WndForPid { DWORD pid; HWND found; };
static BOOL CALLBACK findWndForPid(HWND w, LPARAM l) {
    auto* f = (WndForPid*)l;
    DWORD p = 0;
    GetWindowThreadProcessId(w, &p);
    if (p == f->pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER) && GetWindowTextLengthW(w) > 0) { f->found = w; return FALSE; }
    return TRUE;
}

static void clipSourceName(wchar_t* out, size_t cap) {
    out[0] = 0;
    HWND wnd = (g_cfg.window && IsWindow(g_cfg.window)) ? g_cfg.window : GetForegroundWindow();
    if (wnd != g_cfg.window && !ctl::isFullscreenApp(wnd)) wnd = nullptr;
    DWORD pid = 0;
    if (wnd) GetWindowThreadProcessId(wnd, &pid);
    if (!pid && g_cfg.gamePid) {
        if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, g_cfg.gamePid)) {
            if (WaitForSingleObject(p, 0) == WAIT_TIMEOUT) {
                pid = g_cfg.gamePid;
                WndForPid f{ pid, nullptr };
                EnumWindows(findWndForPid, (LPARAM)&f);
                wnd = f.found;
            }
            CloseHandle(p);
        }
    }
    if (!pid) {
        HWND any = nullptr;
        EnumWindows(ctl::findFullscreenProc, (LPARAM)&any);
        if (any) { wnd = any; GetWindowThreadProcessId(any, &pid); }
    }
    if (pid && pid != GetCurrentProcessId()) appName(pid, wnd, out, cap);
    // safe as a file name: no \ / : * ? " < > | or control characters, at most 40 characters
    size_t j = 0;
    bool space = false;
    for (size_t i = 0; out[i] && j < 40; i++) {
        wchar_t c = out[i];
        if (c < 32 || wcschr(L"\\/:*?\"<>|", c)) c = L' ';
        if (c == L' ') { if (space || j == 0) continue; space = true; } else space = false;
        out[j++] = c;
    }
    out[j] = 0;
    trimSpaces(out);
    if (!out[0]) wcsncpy(out, L"Desktop", cap);
}

// Whole-screen mode has no game handed over at start: the game's sound track follows whichever fullscreen game is
// running (the one in front if it is fullscreen, else any fullscreen game on the main monitor).
static DWORD currentGamePid() {
    HWND w = GetForegroundWindow();
    if (!ctl::isFullscreenApp(w)) { w = nullptr; EnumWindows(ctl::findFullscreenProc, (LPARAM)&w); }
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId() ? 0 : pid;
}

// Copies [off, off+n) of the replay buffer (n <= SCRATCH_BYTES): from RAM, or the SSD buffer's staging memory, or
// its file. Returns false if that part has been overwritten already. *got = bytes copied (may be less than n when the
// file part ends; call again for the rest).
static bool readReplay(uint64_t off, uint8_t* dst, uint32_t n, uint32_t* got) {
    EnterCriticalSection(&g_replayLock);                     // held only for one copy, so the encoder never waits long
    bool ok = g_replay.read(off, dst, n);
    LeaveCriticalSection(&g_replayLock);
    if (ok) { *got = n; return true; }
    if (!g_onDisk) return false;
    // Older than the staging memory: read it from the buffer file, outside the lock. The file read itself checks
    // that nothing newer was written over it meanwhile.
    const uint64_t fl = g_disk.flushed.load();
    if (off >= fl) return false;
    if (fl - off < n) n = (uint32_t)(fl - off);
    if (n > DiskStore::BLOCK) n = (uint32_t)DiskStore::BLOCK;
    EnterCriticalSection(&g_bufFileLock);
    ok = g_disk.readFile(off, dst, n);
    LeaveCriticalSection(&g_bufFileLock);
    if (!ok) return false;
    *got = n;
    return true;
}

// "All sound": every audio track of the clip blended into one, put first in the file, because Windows Media Player,
// Discord, phones and most other players only ever play the first audio track. The separate tracks stay after it
// for the editor. One packet list per track; starts[t] is where track t begins relative to the first video frame
// (100 ns units, negative = before it). Returns false (and the clip is saved without it) if anything fails.
struct AudioPkt { uint64_t off; uint32_t size; };
static bool buildAllSound(const std::vector<AudioPkt>* tracks, const int64_t* starts, int nTracks, uint64_t totalFrames,
                          std::vector<std::vector<uint8_t>>& out, uint32_t* delay) {
    const double R = Mp4Mux::AUDIO_RATE;
    std::vector<int32_t> sum((size_t)totalFrames * 2, 0);
    int used = 0;
    for (int t = 0; t < nTracks; t++) {
        if (tracks[t].empty()) continue;
        std::vector<std::vector<uint8_t>> pk(tracks[t].size());
        for (size_t i = 0; i < pk.size(); i++) {
            pk[i].resize(tracks[t][i].size);
            uint32_t got = 0;
            if (!readReplay(tracks[t][i].off, pk[i].data(), tracks[t][i].size, &got) || got != tracks[t][i].size) return false;
        }
        std::vector<int16_t> pcm;
        uint32_t missing = 0;
        if (!aud::decodeTrack(pk, pcm, &missing)) return false;
        const int64_t at = (int64_t)llround((double)starts[t] * R / 1e7);   // where sample 0 of this track lands
        const int64_t frames = (int64_t)(pcm.size() / 2);
        for (int64_t m = at < 0 ? 0 : at; m < (int64_t)totalFrames; m++) {
            const int64_t d = m - at - (int64_t)missing;
            if (d < 0) continue;
            if (d >= frames) break;
            sum[(size_t)m * 2] += pcm[(size_t)d * 2];
            sum[(size_t)m * 2 + 1] += pcm[(size_t)d * 2 + 1];
        }
        used++;
    }
    if (used < 2) return false;
    int64_t peak = 0;                                        // too loud together: turn the mix down just enough
    for (int32_t x : sum) { const int64_t ax = x < 0 ? -(int64_t)x : x; if (ax > peak) peak = ax; }
    const double scale = peak > 32000 ? 32000.0 / (double)peak : 1.0;
    std::vector<int16_t> mixed(sum.size());
    for (size_t i = 0; i < sum.size(); i++) mixed[i] = (int16_t)(sum[i] * scale);
    return aud::encodeTrack(mixed, out, delay) && !out.empty();
}

// Writes the last g_cfg.clip seconds from the replay ring to a faststart MP4. No re-encode: packets are copied as they are.
// The clips folder: settings.ini [papyrus] clips_dir when the user picked one in the app and it can be used,
// otherwise the default (Videos\\Papyrus, or --outdir). Read at every save, so changing it needs no restart.
static void clipsFolder(wchar_t* out) {
    wchar_t d[MAX_PATH] = L"";
    if (!g_cfg.outDir[0] && g_settingsIni[0])
        GetPrivateProfileStringW(L"papyrus", L"clips_dir", L"", d, MAX_PATH, g_settingsIni);
    if (d[0]) {
        SHCreateDirectoryExW(nullptr, d, nullptr);
        const DWORD a = GetFileAttributesW(d);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) { wcscpy(out, d); return; }
        logf("  [save] clips folder %ls is not usable, saving to %ls instead\n", d, g_outDir);
    }
    wcscpy(out, g_outDir);
}

static void saveClip() {
    const int64_t t0 = qpc();
    static std::vector<AudioPkt> audioPkts[Mp4Mux::MAX_TRACKS];   // kept between saves, so their memory is reused
    int64_t audioStart[Mp4Mux::MAX_TRACKS];
    uint64_t off = 0, end = 0;
    bool have = false;
    EnterCriticalSection(&g_replayLock);
    uint64_t startPkt = 0;
    if (g_ps.complete() && g_replay.clipStart((int64_t)g_cfg.clip * g_cfg.fps, &startPkt)) {
        g_mp4.reset();
        const uint64_t endPkt = g_replay.pktHead;
        off = g_replay.at(startPkt).off;
        end = g_replay.at(endPkt - 1).off + g_replay.at(endPkt - 1).size;
        const int64_t videoStart = g_replay.at(startPkt).t;
        // File tracks: 0 video, 1 "All sound" (made below), 2.. the recorded sound tracks (ring track 1.. + 1).
        for (int t = 0; t < Mp4Mux::MAX_TRACKS; t++) { audioStart[t] = -1; audioPkts[t].clear(); }
        for (uint64_t i = startPkt; i < endPkt; i++) {
            const ReplayRing::Pkt& p = g_replay.at(i);
            const int ft = p.track ? p.track + 1 : 0;
            if (ft >= Mp4Mux::MAX_TRACKS) continue;
            g_mp4.add(ft, p.size, p.key != 0, p.off - off);
            if (ft) {
                if (audioStart[ft] < 0) audioStart[ft] = p.t;
                audioPkts[ft].push_back({ p.off, p.size });
            }
        }
        // Line each audio track up with the first video frame: delay it, or skip its first few samples.
        for (int t = 2; t < Mp4Mux::MAX_TRACKS; t++) {
            if (audioStart[t] < 0) continue;
            const int64_t d = audioStart[t] - videoStart;
            audioStart[t] = d;                               // from here on: relative to the first video frame
            if (d >= 0) g_mp4.tr[t].emptyMs = (uint32_t)(d / 10000);
            else g_mp4.tr[t].skipSamples = (uint32_t)((-d) * Mp4Mux::AUDIO_RATE / 10000000);
        }
        have = g_mp4.tr[0].n >= (uint32_t)g_cfg.fps;        // at least one second of picture
    }
    LeaveCriticalSection(&g_replayLock);
    if (!have) {
        logf("  [save] less than a second in the buffer yet - try again in a moment\n");
        saveFeedback(false, L"The buffer just started. Try again in a second.");
        a_clipsFailed++;
        return;
    }

    // "All sound" first, when there is more than one sound track to blend; its bytes go after the recorded data.
    const uint64_t recordedBytes = end - off;
    std::vector<std::vector<uint8_t>> allSound;
    {
        uint32_t mixDelay = 0;
        const uint64_t totalFrames = (uint64_t)g_mp4.tr[0].n * Mp4Mux::AUDIO_RATE / (uint64_t)g_cfg.fps;
        const int64_t mixT0 = qpc();
        if (buildAllSound(audioPkts + 2, audioStart + 2, Mp4Mux::MAX_TRACKS - 2, totalFrames, allSound, &mixDelay)) {
            uint64_t rel = recordedBytes;
            for (const auto& pk : allSound) { g_mp4.add(1, (uint32_t)pk.size(), false, rel); rel += pk.size(); }
            g_mp4.tr[1].skipSamples = mixDelay;
            g_mp4.tr[1].playSamples = totalFrames;
            logf("  [save] All sound track mixed in %.0f ms\n", qpcMs(qpc() - mixT0));
        } else allSound.clear();
    }
    uint64_t mixBytes = 0;
    for (const auto& pk : allSound) mixBytes += pk.size();

    uint32_t moovLen = g_mp4.moovLength(g_ps);
    const uint64_t dataStart = (uint64_t)Mp4Mux::FTYP_LEN + moovLen + Mp4Mux::MDAT_HDR_LEN;
    moovLen = g_mp4.buildMoov(g_ps, dataStart);

    SYSTEMTIME now; GetLocalTime(&now);
    wchar_t path[MAX_PATH];
    wchar_t source[64];
    wchar_t dir[MAX_PATH];
    clipsFolder(dir);                                   // read now, so a folder change in the app applies right away
    clipSourceName(source, 64);
    swprintf(path, MAX_PATH, L"%ls\\%ls %04d-%02d-%02d %02d-%02d-%02d.mp4", dir, source,
             now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    for (int n = 2; GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && n < 100; n++)   // two saves in the same second
        swprintf(path, MAX_PATH, L"%ls\\%ls %04d-%02d-%02d %02d-%02d-%02d (%d).mp4", dir, source,
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, n);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) { logf("  [save] could not create %ls (Windows error %lu)\n", path, GetLastError()); saveFeedback(false, L"Could not create the file in your clips folder. Check it still exists in Papyrus."); a_clipsFailed++; return; }

    bool ok = true;
    DWORD wr = 0;
    uint8_t hdr[64];
    const DWORD ftypLen = Mp4Mux::writeFtyp(hdr, g_ps.av1);
    ok = ok && WriteFile(f, hdr, ftypLen, &wr, nullptr) && wr == ftypLen;
    ok = ok && WriteFile(f, g_mp4.moov, moovLen, &wr, nullptr) && wr == moovLen;
    const uint64_t dataBytes = recordedBytes + mixBytes;
    const DWORD mdatLen = Mp4Mux::writeMdatHeader(hdr, dataBytes);
    ok = ok && WriteFile(f, hdr, mdatLen, &wr, nullptr) && wr == mdatLen;
    bool evicted = false;
    if (g_onDisk && g_disk.damaged(off)) { evicted = true; ok = false; }   // the disk fell behind while this was recorded
    while (ok && off < end) {
        uint32_t chunk = (uint32_t)((end - off < SCRATCH_BYTES) ? end - off : SCRATCH_BYTES);
        if (!readReplay(off, g_scratch, chunk, &chunk)) { evicted = true; ok = false; break; }
        ok = WriteFile(f, g_scratch, chunk, &wr, nullptr) && wr == chunk;
        off += chunk;
    }
    for (const auto& pk : allSound) {
        if (!ok) break;
        ok = WriteFile(f, pk.data(), (DWORD)pk.size(), &wr, nullptr) && wr == pk.size();
    }
    CloseHandle(f);
    if (!ok) {
        DeleteFileW(path);
        logf("  [save] FAILED: %s\n", evicted ? "the disk was too slow and the start of the clip was overwritten" : "could not write the file (disk full?)");
        saveFeedback(false, evicted ? L"The disk was too slow. Try again." : L"Could not write the file. Is the disk full?");
        a_clipsFailed++;
        return;
    }
    const double secs = (double)g_mp4.tr[0].n / g_cfg.fps;
    logf("  [save] Clip saved (%02d:%02d, %ux%u @ %d fps, %.1f MB) in %.0f ms -> %ls\n", (int)secs / 60, (int)(secs + 0.5) % 60,
         g_encW, g_encH, g_cfg.fps, (double)(dataStart + dataBytes) / 1048576.0, qpcMs(qpc() - t0), path);
    a_clipsSaved++;
    wchar_t detail[128];
    const int whole = (int)(secs + 0.5);
    swprintf(detail, 128, L"%d:%02d  \u00b7  %up %d fps  \u00b7  %.0f MB", whole / 60, whole % 60, g_encH, g_cfg.fps,
             (double)(dataStart + dataBytes) / 1048576.0);
    saveFeedback(true, detail);
}

// ----------------------------------------------------------------------------------------------
// Full recordings (the Record button). The control window sets the "record" event; this thread then copies every packet
// that reaches the replay buffer into a file (rec.h) until the event is cleared, the disk is nearly full, or the worker
// ends. The replay buffer in between is at least 15 s deep, so a slow disk moment loses nothing.
// ----------------------------------------------------------------------------------------------
static const char* const kFileTracks[Mp4Mux::MAX_TRACKS] = { "", "All sound", aud::kLabels[0], aud::kLabels[1], aud::kLabels[2], aud::kLabels[3] };
static wchar_t g_recResult[MAX_PATH] = L"";              // "1" or "0", then a line for the pop-up
static HANDLE  g_evRec = nullptr, g_evRecActive = nullptr, g_evRecQuit = nullptr;
static rec::Writer g_rec;
static constexpr uint64_t REC_MIN_FREE = 1ull << 30;     // stop and save when less than this is left on the disk

static inline int64_t nowT() { return (int64_t)((double)qpc() * 1e7 / (double)g_qpf); }

static void recReport(bool ok, const wchar_t* text) {
    char u[900] = "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, u + 2, sizeof u - 2, nullptr, nullptr);
    if (n <= 0) u[2] = 0;
    u[0] = ok ? '1' : '0'; u[1] = '\n';
    writeSmallFile(g_recResult, u);
}

static void recDetail(const rec::Result& r, wchar_t* out, size_t cap) {
    const int s = (int)(r.seconds + 0.5);
    wchar_t len[32];
    if (s >= 3600) swprintf(len, 32, L"%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else swprintf(len, 32, L"%d:%02d", s / 60, s % 60);
    const double mb = (double)r.bytes / 1048576.0;
    if (mb >= 1000) swprintf(out, cap, L"%ls  \u00b7  %up %u fps  \u00b7  %.1f GB", len, r.height, r.fps, mb / 1024.0);
    else swprintf(out, cap, L"%ls  \u00b7  %up %u fps  \u00b7  %.0f MB", len, r.height, r.fps, mb);
}

struct RecFiles { wchar_t dir[MAX_PATH], data[MAX_PATH], idx[MAX_PATH], final[MAX_PATH]; uint64_t maxBytes; };

static uint64_t freeOn(const wchar_t* dir) {
    ULARGE_INTEGER f{};
    return GetDiskFreeSpaceExW(dir, &f, nullptr, nullptr) ? f.QuadPart : ~0ull;
}

// Picks the names and opens the working files. Returns a problem to show, or null.
static const wchar_t* recOpen(RecFiles& f, const HevcParamSets& ps) {
    wchar_t clips[MAX_PATH], source[64];
    clipsFolder(clips);
    if (wcslen(clips) > MAX_PATH - 110) return L"The clips folder's path is too long for recordings.";
    swprintf(f.dir, MAX_PATH, L"%ls\\Recordings", clips);
    SHCreateDirectoryExW(nullptr, f.dir, nullptr);
    if (freeOn(f.dir) < REC_MIN_FREE * 2) return L"Not enough free space. Recording needs at least 2 GB.";
    f.maxBytes = ~0ull;
    wchar_t root[MAX_PATH], fs[32] = L"";
    if (GetVolumePathNameW(f.dir, root, MAX_PATH) && GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, 32) &&
        !wcsncmp(fs, L"FAT", 3)) f.maxBytes = 4000000000ull;                   // FAT32 cannot hold files over 4 GB
    clipSourceName(source, 64);
    SYSTEMTIME now; GetLocalTime(&now);
    for (int n = 1; n < 100; n++) {
        wchar_t base[MAX_PATH], more[16] = L"";
        if (n > 1) swprintf(more, 16, L" (%d)", n);
        swprintf(base, MAX_PATH, L"%ls\\%ls %04d-%02d-%02d %02d-%02d-%02d%ls", f.dir, source, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, more);
        swprintf(f.final, MAX_PATH, L"%ls.mp4", base);
        swprintf(f.data, MAX_PATH, L"%ls.recording", base);
        swprintf(f.idx, MAX_PATH, L"%ls.recording-index", base);
        if (GetFileAttributesW(f.final) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(f.data) == INVALID_FILE_ATTRIBUTES) break;
    }
    if (!g_rec.open(f.data, f.idx, g_encW, g_encH, (uint32_t)g_cfg.fps, ps)) return L"Could not create the file in your clips folder. Check it still exists in Papyrus.";
    logf("  [record] started -> %ls\n", f.final);
    return nullptr;
}

static bool recReadRange(uint64_t off, uint8_t* dst, uint32_t n) {
    while (n) {
        uint32_t got = 0;
        if (!readReplay(off, dst, n, &got) || !got) return false;
        off += got; dst += got; n -= got;
    }
    return true;
}

static DWORD WINAPI recordThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    enum { BATCH = 256, PIECE = 1 << 20 };
    static ReplayRing::Pkt batch[BATCH];
    uint8_t* piece = nullptr;
    static RecFiles files;
    HANDLE hs[2] = { g_evRecQuit, g_evRec };
    for (;;) {
        if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        // Start at the next keyframe, asked for right now
        if (!piece) piece = (uint8_t*)VirtualAlloc(nullptr, PIECE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!piece) break;
        aud::g_mixWanted.store(true);
        EnterCriticalSection(&g_replayLock);
        uint64_t cur = g_replay.pktHead;
        LeaveCriticalSection(&g_replayLock);
        g_forceKey.store(true);
        bool open = false, needKey = true, videoDone = false;
        int64_t stopT = 0;
        ULONGLONG stopTick = 0, spaceTick = GetTickCount64();
        const wchar_t* why = nullptr;                    // why it ended by itself
        const wchar_t* problem = nullptr;
        for (;;) {
            if (!stopT && (WaitForSingleObject(g_evRec, 0) != WAIT_OBJECT_0 || WaitForSingleObject(g_evRecQuit, 0) == WAIT_OBJECT_0)) {
                stopT = nowT();                          // keep what was captured up to now; sound takes a moment to arrive
                stopTick = GetTickCount64();
            }
            int n = 0;
            bool lost = false;
            HevcParamSets ps;
            EnterCriticalSection(&g_replayLock);
            if (cur < g_replay.pktTail) { lost = true; cur = g_replay.pktTail; }
            while (n < BATCH && cur + (uint64_t)n < g_replay.pktHead) { batch[n] = g_replay.at(cur + (uint64_t)n); n++; }
            if (!open) ps = g_ps;
            LeaveCriticalSection(&g_replayLock);
            if (lost && open) { needKey = true; logf("  [record] the disk was too slow: skipping to the next keyframe\n"); }
            for (int i = 0; i < n && !problem; i++) {
                const ReplayRing::Pkt& p = batch[i];
                if (g_onDisk && g_disk.damaged(p.off)) { needKey = true; continue; }
                if (p.track == 0) {
                    if (stopT && p.t > stopT) videoDone = true;
                    if (videoDone) continue;
                    if (needKey && !p.key) continue;
                    if (!open) {
                        if (!ps.complete()) continue;
                        problem = recOpen(files, ps);
                        if (problem) break;
                        open = true;
                        SetEvent(g_evRecActive);
                    }
                    uint32_t at = p.size < (uint32_t)PIECE ? p.size : (uint32_t)PIECE;
                    if (!recReadRange(p.off, piece, at)) { needKey = true; continue; }      // overwritten already: resume at a keyframe
                    needKey = false;
                    g_rec.beginVideo(p.key != 0, p.t);
                    g_rec.put(piece, at);
                    while (at < p.size) {
                        const uint32_t part = p.size - at < (uint32_t)PIECE ? p.size - at : (uint32_t)PIECE;
                        if (!recReadRange(p.off + at, piece, part)) { memset(piece, 0, part); needKey = true; }
                        g_rec.put(piece, part);
                        at += part;
                    }
                    g_rec.endVideo(p.key != 0, p.size);
                } else if (open && !(stopT && p.t > stopT)) {
                    // in the buffer: 1.. the separate tracks, last the live mix. In the file: 1 the mix, 2.. the separate tracks.
                    const int ft = p.track == aud::MAX_TRACKS + 1 ? 1 : p.track + 1;
                    if (p.size <= rec::Writer::AUDIO_MAX && recReadRange(p.off, piece, p.size))
                        if (uint8_t* d = g_rec.audioSlot(ft, p.t, p.size)) memcpy(d, piece, p.size);
                }
            }
            cur += (uint64_t)n;
            if (problem) break;
            if (g_rec.failed) { why = L"Stopped: the disk is full or was removed."; break; }
            if (stopT && GetTickCount64() - stopTick >= 800 && n < BATCH) break;
            if (!stopT && open && GetTickCount64() - spaceTick > 3000) {
                spaceTick = GetTickCount64();
                if (freeOn(files.dir) < REC_MIN_FREE) why = L"Stopped: the disk is almost full.";
                else if (g_rec.bytes > files.maxBytes) why = L"Stopped at 4 GB: this drive (FAT32) can't hold bigger files.";
                else if (g_rec.frames > (uint64_t)g_cfg.fps * 12 * 3600) why = L"Stopped at 12 hours, the longest one recording can be.";
                if (why) break;
            }
            if (n < BATCH) WaitForSingleObject(g_evRecQuit, stopT ? 20 : 100);
            if (stopT && n < BATCH) Sleep(20);
        }
        aud::g_mixWanted.store(false);
        if (problem) { logf("  [record] could not start: %ls\n", problem); recReport(false, problem); }
        else if (open) {
            const int64_t t0 = qpc();
            g_rec.flush();
            g_rec.close();
            rec::Result r;
            std::string err;
            if (rec::finish(files.data, files.idx, files.final, kFileTracks, r, err)) {
                wchar_t d[128], text[300];
                recDetail(r, d, 128);
                if (why) swprintf(text, 300, L"%ls %ls", why, d); else wcscpy(text, d);
                logf("  [record] saved %.1f s, %.1f MB, finished in %.0f ms (silent frames added %llu, sound frames dropped %llu)%s\n", r.seconds,
                     (double)r.bytes / 1048576.0, qpcMs(qpc() - t0), (unsigned long long)g_rec.silentFrames, (unsigned long long)g_rec.droppedSound,
                     why ? " - ended by itself" : "");
                recReport(true, text);
            } else {
                logf("  [record] FAILED to finish: %s\n", err.c_str());
                recReport(false, L"It could not be finished. Papyrus tries again the next time it starts.");
            }
            ResetEvent(g_evRecActive);
        }
        // Ended by itself: wait until the control window has noticed before a new one can start
        while (WaitForSingleObject(g_evRec, 0) == WAIT_OBJECT_0 && WaitForSingleObject(g_evRecQuit, 50) != WAIT_OBJECT_0) {}
        if (WaitForSingleObject(g_evRecQuit, 0) == WAIT_OBJECT_0) break;
    }
    return 0;
}

// Recordings a crash or power cut left unfinished: turn them into normal MP4s. Runs in the tray program at start-up and
// after the recorder died. A recording that is still running is locked, so it is never touched. Returns how many it saved.
int recoverRecordings() {
    wchar_t clips[MAX_PATH], pattern[MAX_PATH];
    clipsFolder(clips);
    if (wcslen(clips) > MAX_PATH - 110) return 0;
    swprintf(pattern, MAX_PATH, L"%ls\\Recordings\\*.recording", clips);
    std::vector<std::wstring> found;
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW(pattern, &fd);
    if (fh == INVALID_HANDLE_VALUE) return 0;
    do {
        const std::wstring n = fd.cFileName;
        if (n.size() > 10 && n.substr(n.size() - 10) == L".recording") found.push_back(std::wstring(clips) + L"\\Recordings\\" + n.substr(0, n.size() - 10));
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
    int saved = 0;
    for (const std::wstring& b : found) {
        std::wstring out = b + L".mp4";
        if (GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) out = b + L" (recovered).mp4";
        rec::Result r;
        std::string err;
        if (rec::finish((b + L".recording").c_str(), (b + L".recording-index").c_str(), out.c_str(), kFileTracks, r, err)) saved++;
    }
    return saved;
}

static DWORD WINAPI saveThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    // Waits for save requests and, in between, runs the "Clip saved" pop-up's messages (it belongs to this thread).
    for (;;) {
        const DWORD r = MsgWaitForMultipleObjects(1, &g_evSave, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) {
            if (g_saveQuit.load()) break;
            saveClip();
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    note::close();
    return 0;
}

// Clip editor: black frames for the parts of an edited clip that have sound but no picture.
// A black picture goes through the same GPU colour conversion and NVENC settings the recorder uses, so the frames
// usually share the clip's parameter sets. Output: length-prefixed samples without parameter sets, first one a keyframe.
static bool makeBlackFrames(uint32_t width, uint32_t height, uint32_t fps, int frames, std::vector<std::vector<uint8_t>>& samples, HevcParamSets& ps) {
    if (frames <= 0) return false;
    const bool wantAv1 = ps.av1;
    g_cfg.codec = wantAv1 ? 1 : 0;                       // the clip's own codec
    g_monitor = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    g_cfg.fps = (int)fps;
    g_cfg.preset = 0;
    g_cfg.bitrateSet = false;
    createDevice();
    g_srcW = g_encW = width & ~1u;
    g_srcH = g_encH = height & ~1u;
    applyAutoTier();
    createVideoProcessor();

    const SIZE_T bytes = (SIZE_T)g_srcW * g_srcH * 4;
    void* zeros = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);     // all zero = black
    if (!zeros) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = g_srcW; td.Height = g_srcH; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = zeros; init.SysMemPitch = g_srcW * 4;
    ID3D11Texture2D* tex = nullptr;
    hrcheck(g_dev->CreateTexture2D(&td, &init, &tex), "Create black texture");
    VirtualFree(zeros, 0, MEM_RELEASE);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
    iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ID3D11VideoProcessorInputView* view = nullptr;
    hrcheck(g_vdev->CreateVideoProcessorInputView(tex, g_vpEnum, &iv, &view), "Create black input view");

    // NVENC on NVIDIA, else the Windows encoder (an AMD or Intel PC, or a clip made with it): same choice as recording
    {
        DXGI_ADAPTER_DESC ad{};
        IDXGIDevice* dx = nullptr;
        IDXGIAdapter* adp = nullptr;
        if (SUCCEEDED(g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx)) && SUCCEEDED(dx->GetAdapter(&adp))) { adp->GetDesc(&ad); adp->Release(); }
        if (dx) dx->Release();
        if (ad.VendorId != 0x10DE) g_useMf = true;
    }
    if (g_useMf) {
        initEncoder();
        if (wantAv1 && g_cfg.codec != 1) return false;
        ps.av1 = wantAv1;
        for (int i = 0; i < POOL; i++) {
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = view;
            hrcheck(g_vctx->VideoProcessorBlt(g_vp, g_nv12View[i], 0, 1, &stream), "GPU colour conversion");
        }
        static std::vector<std::vector<uint8_t>>* s_out;
        static HevcParamSets* s_ps;
        s_out = &samples;
        s_ps = &ps;
        const bool ok = mfe::encodeAll(POOL, frames, [](const uint8_t* d, uint32_t n, bool, int64_t) {
            std::vector<uint8_t> sample;
            videoToSample(d, n, *s_ps, [&](const uint8_t* x, uint32_t k) { sample.insert(sample.end(), x, x + k); });
            s_out->push_back(std::move(sample));
        });
        destroyEncoder();
        view->Release();
        tex->Release();
        return ok && (int)samples.size() == frames && ps.complete();
    }
    initEncoder();
    if (wantAv1 && g_cfg.codec != 1) return false;      // this card cannot make AV1 frames
    ps.av1 = wantAv1;
    static NV_ENC_PIC_PARAMS pp;
    uint64_t submitted = 0, completed = 0;
    auto complete = [&]() {
        const int idx = (int)(completed % POOL);
        if (g_async && WaitForSingleObject(g_ev[idx], 10000) != WAIT_OBJECT_0) fatal("NVENC did not finish a frame within 10 seconds");
        NV_ENC_LOCK_BITSTREAM lb{};
        lb.version = NV_ENC_LOCK_BITSTREAM_VER;
        lb.outputBitstream = g_bs[idx];
        nvcheck(g_nv.nvEncLockBitstream(g_enc, &lb), "LockBitstream");
        std::vector<uint8_t> sample;
        videoToSample((const uint8_t*)lb.bitstreamBufferPtr, lb.bitstreamSizeInBytes, ps,
                             [&](const uint8_t* d, uint32_t n) { sample.insert(sample.end(), d, d + n); });
        samples.push_back(std::move(sample));
        nvcheck(g_nv.nvEncUnlockBitstream(g_enc, g_bs[idx]), "UnlockBitstream");
        nvcheck(g_nv.nvEncUnmapInputResource(g_enc, g_mapped[idx]), "UnmapInputResource");
        completed++;
    };
    for (int k = 0; k < frames; k++) {
        while (submitted - completed >= POOL) complete();
        const int idx = (int)(submitted % POOL);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = view;
        hrcheck(g_vctx->VideoProcessorBlt(g_vp, g_nv12View[idx], 0, 1, &stream), "GPU colour conversion");
        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = g_reg[idx];
        nvcheck(g_nv.nvEncMapInputResource(g_enc, &map), "MapInputResource");
        g_mapped[idx] = map.mappedResource;
        memset(&pp, 0, sizeof pp);
        pp.version = NV_ENC_PIC_PARAMS_VER;
        pp.inputWidth = g_encW; pp.inputHeight = g_encH; pp.inputPitch = g_encW;
        pp.inputBuffer = map.mappedResource;
        pp.bufferFmt = map.mappedBufferFmt;
        pp.outputBitstream = g_bs[idx];
        pp.completionEvent = g_async ? g_ev[idx] : nullptr;
        pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pp.inputTimeStamp = (uint64_t)k;
        pp.inputDuration = 1;
        nvcheck(g_nv.nvEncEncodePicture(g_enc, &pp), "EncodePicture");
        submitted++;
    }
    while (completed < submitted) complete();
    destroyEncoder();
    view->Release();
    tex->Release();
    return !samples.empty() && ps.complete();
}

static BOOL WINAPI ctrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_stop.store(true);
        if (type == CTRL_CLOSE_EVENT) Sleep(4000);        // window closed: give the engine time to shut down cleanly
        return TRUE;
    }
    return FALSE;
}

static void usage() {
    printf("Papyrus engine " PAPYRUS_VERSION "\n\n"
           "papyrus-engine.exe [options]\n"
           " Modes\n"
           "  --replay       instant replay: keep the last seconds in RAM, save an .mp4 when the hotkey is pressed\n"
           "  (no mode)      open the Papyrus control window (tray icon and switches)\n"
           "  --tray         same, but start hidden in the tray\n"
           "  --record       record straight to an .mp4 for --seconds\n"
           "  --bench4k      synthetic 3840x2160 encoder benchmark at presets P3, P4, P5 (no capture, no file)\n"
           "  --list         list monitors and exit\n"
           " Replay options\n"
           "  --clip N       replay length in seconds: 15, 30, 60, 120 or 300 (default 30)\n"
           "  --hotkey K     save hotkey, e.g. ctrl+shift+f9 (default) or alt+f10\n"
           "  --autosave N   test helper: save one clip automatically after N seconds\n"
           "  --encoder E    auto (default: NVENC on NVIDIA, else Windows), nvenc, or windows (AMD, Intel, NVIDIA)\n"
           "  --codec C      hevc (default) or av1 (RTX 40 and newer: smaller files; older cards record HEVC)\n"
           "  --buffer M     replay buffer storage: auto (default; SSD at 4K or for clips over 60 s), ram or disk\n"
           "  --buffer-dir D folder for the SSD buffer file (default %%LOCALAPPDATA%%\\Opifex\\Papyrus\\buffer)\n"
           "  --game-pid N   record this process's sound as the \"Game\" track (Spotify and Discord get their own; nothing else is recorded)\n"
           "  --mic          also record the default microphone as a separate track\n"
           "  --no-audio     video only\n"
           " Common options\n"
           "  --seconds N    how long to run (record: default 60; replay: default until Ctrl+C)\n"
           "  --fps N        frames per second (default 120)\n"
           "  --height N     clip height, e.g. 1080; scaled down on the GPU, never up (default: same as the screen)\n"
           "  --bitrate N    target bitrate in Mbps (default: from the quality ladder for the resolution)\n"
           "  --maxrate N    maximum bitrate in Mbps\n"
           "  --preset N     NVENC preset 3, 4 or 5 (default: P3 above 1440p120, otherwise P4)\n"
           "  --monitor N    which monitor (see --list; default = primary)\n"
           "  --delay N      countdown before recording starts, seconds (record mode, default 5)\n"
           "  --no-cursor    do not record the mouse cursor\n"
           "  --discard      record mode: encode but do not write a file (long soak tests)\n"
           "  --raw          record mode: write a raw .h265 stream instead of an .mp4\n"
           "  --out FILE     record mode: output file\n"
           "  --outdir DIR   folder for clips and recordings (default: Videos\\Papyrus)\n"
           "  --open-clips   open the clips folder and exit\n"
           "  --pause        wait for a key before closing the window\n");
}

int wmain(int argc, wchar_t** argv) {
    InitializeCriticalSection(&g_logLock);
    setlocale(LC_ALL, ".UTF8");
    SetConsoleOutputCP(CP_UTF8);
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_qpf = f.QuadPart;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Papyrus is a windowed program. Modes that print results (benchmark, self-test, record) get a console here;
    // the control window and the hidden worker never open one.
    bool wantConsole = false, isChild = false;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--child") || !wcscmp(argv[i], L"--info") || !wcscmp(argv[i], L"--edit") || !wcscmp(argv[i], L"--peaks") || !wcscmp(argv[i], L"--extract-audio")) isChild = true;   // no console for background jobs
        else if (wcscmp(argv[i], L"--tray") && wcscmp(argv[i], L"--open-clips")) wantConsole = true;
    }
    if (wantConsole && !isChild && (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole())) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        freopen("CONIN$", "r", stdin);
        SetConsoleTitleW(L"Papyrus");
    }

    for (int i = 1; i < argc; i++) {
        auto is = [&](const wchar_t* s) { return wcscmp(argv[i], s) == 0; };
        auto num = [&](int lo, int hi) {
            if (i + 1 >= argc) { usage(); ExitProcess(2); }
            int v = _wtoi(argv[++i]);
            if (v < lo || v > hi) { printf("Value out of range for %ls (allowed %d..%d)\n", argv[i - 1], lo, hi); ExitProcess(2); }
            return v;
        };
        if (is(L"--seconds")) { g_cfg.seconds = num(1, 24 * 3600); g_cfg.secondsSet = true; }
        else if (is(L"--fps")) g_cfg.fps = num(1, 240);
        else if (is(L"--bitrate")) { g_cfg.bitrateMbps = num(1, 400); g_cfg.bitrateSet = true; if (g_cfg.maxrateMbps < g_cfg.bitrateMbps * 3 / 2) g_cfg.maxrateMbps = g_cfg.bitrateMbps * 3 / 2; }
        else if (is(L"--maxrate")) g_cfg.maxrateMbps = num(1, 600);
        else if (is(L"--replay")) g_cfg.replay = true;
        else if (is(L"--record")) g_cfg.record = true;
        else if (is(L"--child")) g_cfg.child = true;
        else if (is(L"--tray")) g_cfg.tray = true;
        else if (is(L"--no-hotkey")) g_cfg.noHotkey = true;
        else if (is(L"--game-pid")) g_cfg.gamePid = (DWORD)num(1, 0x7fffffff);
        else if (is(L"--encoder") && i + 1 < argc) { ++i; g_cfg.encoder = !_wcsicmp(argv[i], L"nvenc") ? 1 : !_wcsicmp(argv[i], L"windows") ? 2 : 0; }
        else if (is(L"--codec") && i + 1 < argc) { ++i; g_cfg.codec = !_wcsicmp(argv[i], L"av1") ? 1 : 0; }
        else if (is(L"--buffer") && i + 1 < argc) { ++i; g_cfg.bufferMode = !wcscmp(argv[i], L"ram") ? 1 : !wcscmp(argv[i], L"disk") ? 2 : 0; }
        else if (is(L"--buffer-dir") && i + 1 < argc) wcsncpy(g_cfg.bufferDir, argv[++i], MAX_PATH - 1);
        else if (is(L"--window") && i + 1 < argc) g_cfg.window = (HWND)(uintptr_t)wcstoull(argv[++i], nullptr, 10);
        else if (is(L"--mic")) g_cfg.mic = true;
        else if (is(L"--no-audio")) g_cfg.noAudio = true;
        else if (is(L"--info") && i + 1 < argc) wcsncpy(g_cfg.infoIn, argv[++i], MAX_PATH - 1);
        else if (is(L"--edit") && i + 1 < argc) wcsncpy(g_cfg.editIn, argv[++i], MAX_PATH - 1);
        else if (is(L"--peaks") && i + 1 < argc) wcsncpy(g_cfg.peaksIn, argv[++i], MAX_PATH - 1);
        else if (is(L"--extract-audio") && i + 1 < argc) wcsncpy(g_cfg.extractIn, argv[++i], MAX_PATH - 1);
        else if (is(L"--mix")) g_cfg.editMix = true;
        else if (is(L"--start") && i + 1 < argc) g_cfg.editStart = _wtoi64(argv[++i]);
        else if (is(L"--end") && i + 1 < argc) g_cfg.editEnd = _wtoi64(argv[++i]);
        else if (is(L"--atrack") && i + 1 < argc) {                       // N:keep:startMs:endMs:volumePercent
            int n = 0, keep = 1, gain = 100;
            long long a = 0, b = -1;
            if (swscanf(argv[++i], L"%d:%d:%lld:%lld:%d", &n, &keep, &a, &b, &gain) == 5 && n >= 1 && n <= 4) {
                g_cfg.edits[n - 1].keep = keep != 0; g_cfg.edits[n - 1].startMs = a; g_cfg.edits[n - 1].endMs = b; g_cfg.edits[n - 1].gainPercent = gain;
            }
        }
        else if (is(L"--height")) g_cfg.height = num(240, 4320);
        else if (is(L"--parent")) g_cfg.parentPid = (DWORD)num(1, 0x7fffffff);
        else if (is(L"--clip")) { g_cfg.clip = num(5, 300); }
        else if (is(L"--autosave")) g_cfg.autosave = num(1, 24 * 3600);
        else if (is(L"--hotkey") && i + 1 < argc) {
            if (!parseHotkey(argv[++i])) { printf("Could not understand the hotkey \"%ls\". Examples: alt+f10, ctrl+shift+f9\n", argv[i]); return 2; }
        }
        else if (is(L"--monitor")) g_cfg.monitor = num(0, 15);
        else if (is(L"--delay")) g_cfg.delay = num(0, 600);
        else if (is(L"--preset")) g_cfg.preset = num(3, 5);
        else if (is(L"--no-cursor")) g_cfg.cursor = false;
        else if (is(L"--discard")) g_cfg.discard = true;
        else if (is(L"--raw")) g_cfg.raw = true;
        else if (is(L"--bench4k")) g_cfg.bench = true;
        else if (is(L"--list")) g_cfg.list = true;
        else if (is(L"--pause")) g_cfg.pause = true;
        else if (is(L"--open-clips")) g_cfg.openClips = true;
        else if (is(L"--outdir") && i + 1 < argc) wcsncpy(g_cfg.outDir, argv[++i], MAX_PATH - 1);
        else if (is(L"--out") && i + 1 < argc) wcsncpy(g_cfg.out, argv[++i], MAX_PATH - 1);
        else { usage(); return is(L"--help") || is(L"-h") || is(L"/?") ? 0 : 2; }
    }
    if (g_cfg.maxrateMbps < g_cfg.bitrateMbps) g_cfg.maxrateMbps = g_cfg.bitrateMbps;
    if (g_cfg.replay) { g_cfg.delay = 0; g_cfg.discard = false; g_cfg.raw = false; }

    g_pauseAtExit = g_cfg.pause;

    // Clips and recordings go to Videos\Papyrus; settings and logs to %LOCALAPPDATA%\Opifex\Papyrus (both writable
    // without admin rights). Versions before 0.17 used %LOCALAPPDATA%\Papyrus: that folder is moved over once.
    wchar_t outDir[MAX_PATH] = L"", logDir[MAX_PATH] = L"", dataDir[MAX_PATH] = L"";
    PWSTR known = nullptr;
    if (g_cfg.outDir[0]) wcscpy(outDir, g_cfg.outDir);
    else if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_CREATE, nullptr, &known))) swprintf(outDir, MAX_PATH, L"%ls\\Papyrus", known);
    if (known) { CoTaskMemFree(known); known = nullptr; }
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &known))) {
        wchar_t opifex[MAX_PATH], old[MAX_PATH];
        swprintf(opifex, MAX_PATH, L"%ls\\Opifex", known);
        swprintf(old, MAX_PATH, L"%ls\\Papyrus", known);
        swprintf(logDir, MAX_PATH, L"%ls\\Opifex\\Papyrus", known);
        CreateDirectoryW(opifex, nullptr);
        if (GetFileAttributesW(logDir) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES &&
            !MoveFileExW(old, logDir, 0)) {
            // could not move it whole (something has a file open): bring the settings at least
            CreateDirectoryW(logDir, nullptr);
            for (const wchar_t* f : { L"settings.ini", L"clip-games.txt" }) {
                wchar_t a[MAX_PATH], b[MAX_PATH];
                swprintf(a, MAX_PATH, L"%ls\\%ls", old, f);
                swprintf(b, MAX_PATH, L"%ls\\%ls", logDir, f);
                CopyFileW(a, b, TRUE);
            }
        }
        wcscpy(dataDir, logDir);
        CreateDirectoryW(logDir, nullptr);
        wcscat(logDir, L"\\logs");
    }
    if (known) CoTaskMemFree(known);
    if (!outDir[0] || !logDir[0]) {                       // last resort: next to the exe
        wchar_t exeDir[MAX_PATH];
        GetModuleFileNameW(nullptr, exeDir, MAX_PATH);
        if (wchar_t* slash = wcsrchr(exeDir, L'\\')) *slash = 0;
        if (!outDir[0]) swprintf(outDir, MAX_PATH, L"%ls\\output", exeDir);
        if (!logDir[0]) wcscpy(logDir, outDir);
    }
    CreateDirectoryW(outDir, nullptr);
    CreateDirectoryW(logDir, nullptr);
    wcscpy(g_outDir, outDir);
    if (!dataDir[0]) wcscpy(dataDir, logDir);
    swprintf(g_settingsIni, MAX_PATH, L"%ls\\settings.ini", dataDir);

    // Clip editor jobs for the Studio app: no window, result in the exit code, any error text in last-edit-error.txt.
    if (g_cfg.infoIn[0] || g_cfg.editIn[0] || g_cfg.peaksIn[0] || g_cfg.extractIn[0]) {
        wchar_t errPath[MAX_PATH];
        swprintf(errPath, MAX_PATH, L"%ls\\last-edit-error.txt", dataDir);
        DeleteFileW(errPath);
        std::string err;
        bool ok;
        if (g_cfg.infoIn[0]) ok = edit::writeInfo(g_cfg.infoIn, g_cfg.out, err);
        else if (g_cfg.peaksIn[0]) ok = edit::writePeaks(g_cfg.peaksIn, g_cfg.out, 800, aud::decodeTrack, err);
        else if (g_cfg.extractIn[0]) ok = edit::extractAudio(g_cfg.extractIn, g_outDir, err);
        else {
            aud::g_cfg.qpcFreq = g_qpf;
            int64_t actual = 0;
            wcscpy(g_errPath, errPath);                  // if the graphics card cannot make the black frames, say why
            edit::Tools tools;
            tools.regain = aud::regain;
            tools.decode = aud::decodeTrack;
            tools.encode = aud::encodeTrack;
            tools.black = makeBlackFrames;
            ok = edit::trim(g_cfg.editIn, g_cfg.out, g_cfg.editStart, g_cfg.editEnd, g_cfg.edits, 4, g_cfg.editMix, tools, &actual, err);
            if (!ok) DeleteFileW(g_cfg.out);
        }
        if (!ok) writeSmallFile(errPath, err.c_str());
        return ok ? 0 : 1;
    }

    // No mode given: this is the control window (tray icon + switches). It starts the worker on demand.
    if (!g_cfg.replay && !g_cfg.record && !g_cfg.bench && !g_cfg.list && !g_cfg.openClips) {
        wchar_t ver[64];
        swprintf(ver, 64, L"version %hs", PAPYRUS_VER);
        return ctl::run(g_cfg.tray, outDir, dataDir, ver);
    }
    if (g_cfg.child) {
        swprintf(g_errPath, MAX_PATH, L"%ls\\last-error.txt", dataDir);
        swprintf(g_statPath, MAX_PATH, L"%ls\\status.txt", dataDir);
        g_pauseAtExit = false;
    }
    if (g_cfg.openClips) {
        ShellExecuteW(nullptr, L"open", outDir, nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }
    wchar_t logPath[MAX_PATH];
    SYSTEMTIME now; GetLocalTime(&now);
    wchar_t stamp[32];
    swprintf(stamp, 32, L"%04d%02d%02d-%02d%02d%02d", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    if (!g_cfg.out[0]) swprintf(g_cfg.out, MAX_PATH, L"%ls\\papyrus-%ls.%ls", outDir, stamp, g_cfg.raw ? L"h265" : L"mp4");
    swprintf(logPath, MAX_PATH, L"%ls\\papyrus-%ls.log", logDir, stamp);
    if (!g_cfg.list) g_log = _wfopen(logPath, L"w");

    logf("Papyrus engine " PAPYRUS_VERSION "\n");

    MonEnum me{ g_cfg.monitor, 0, nullptr, g_cfg.list };
    if (g_cfg.list) logf("Monitors:\n");
    EnumDisplayMonitors(nullptr, nullptr, monEnumProc, (LPARAM)&me);
    if (g_cfg.list) { pauseIfAsked(); return 0; }
    g_monitor = g_cfg.monitor < 0 ? MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY) : me.found;
    if (!g_monitor) fatal("Monitor %d does not exist. Run with --list to see the monitors.", g_cfg.monitor);
    if (g_cfg.window) {
        if (!IsWindow(g_cfg.window)) fatal("The game window has already closed.");
        g_monitor = MonitorFromWindow(g_cfg.window, MONITOR_DEFAULTTOPRIMARY);     // for the "Clip saved" pop-up
    }

    SetConsoleCtrlHandler(ctrlHandler, TRUE);
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

    if (g_cfg.bench) {
        createDevice();
        g_srcW = g_encW = 3840;
        g_srcH = g_encH = 2160;
        applyAutoTier();
        createVideoProcessor();
        runBench4k();
        if (g_log) { logf("  Log: %ls\n", logPath); fclose(g_log); }
        pauseIfAsked();
        return 0;
    }

    const int64_t tStartup = qpc();
#ifdef PAPYRUS_TEST_FEED
    g_srcW = g_encW = 640; g_srcH = g_encH = 360;
    applyAutoTier();
#else
    createDevice();
    startCapture();
    applyAutoTier();
    createVideoProcessor();
    initEncoder();
#endif
    const double startupMs = qpcMs(qpc() - tStartup);

    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const bool hiRes = g_timer != nullptr;
    if (!g_timer) { timeBeginPeriod(1); g_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr); }

    if (g_cfg.replay) {
        // The buffer: (clip + 2 s spare) at the target bitrate plus 15 % headroom, allocated once.
        // In RAM it is one slab. On the SSD it is one pre-sized file with a 32 MB staging ring in RAM.
        g_slabBytes = papyrusSlabBytes(g_cfg.bitrateMbps, g_cfg.clip);
        uint8_t* slab = nullptr;
        const bool wantDisk = g_cfg.bufferMode == 2 || (g_cfg.bufferMode == 0 && (g_encH >= 2160 || g_cfg.clip > 60));
        if (wantDisk) {
            wchar_t dir[MAX_PATH];
            if (g_cfg.bufferDir[0]) wcscpy(dir, g_cfg.bufferDir);
            else swprintf(dir, MAX_PATH, L"%ls\\buffer", dataDir);
            SHCreateDirectoryExW(nullptr, dir, nullptr);
            // leftovers from a recorder that was killed: open files cannot be deleted, so this never touches a running one
            wchar_t pattern[MAX_PATH], stale[MAX_PATH];
            swprintf(pattern, MAX_PATH, L"%ls\\replay-*.buf", dir);
            WIN32_FIND_DATAW fd;
            HANDLE fh = FindFirstFileW(pattern, &fd);
            if (fh != INVALID_HANDLE_VALUE) {
                do { swprintf(stale, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName); DeleteFileW(stale); } while (FindNextFileW(fh, &fd));
                FindClose(fh);
            }
            wchar_t path[MAX_PATH];
            swprintf(path, MAX_PATH, L"%ls\\replay-%lu.buf", dir, GetCurrentProcessId());
            char err[200] = "";
            ULARGE_INTEGER freeBytes{};
            const uint64_t need = g_slabBytes + (1ull << 30);          // keep at least 1 GB free for everything else
            if (GetDiskFreeSpaceExW(dir, &freeBytes, nullptr, nullptr) && freeBytes.QuadPart < need)
                snprintf(err, sizeof err, "not enough free space: the buffer needs %llu MB plus 1 GB to spare", (unsigned long long)(g_slabBytes >> 20));
            else if (g_disk.open(path, g_slabBytes, 32ull << 20, err, sizeof err)) {
                g_onDisk = true;
                g_slabBytes = g_disk.cap;
                g_replay.store = &g_disk;
                logf("Replay buffer on the SSD: %llu MB file in %ls, %llu MB in memory\n", (unsigned long long)(g_disk.cap >> 20), dir,
                     (unsigned long long)(g_disk.stageCap >> 20));
            }
            if (!g_onDisk) {
                g_disk.close();
                if (g_cfg.bufferMode == 2) fatal("Could not put the replay buffer on the SSD (%ls): %s. Pick another folder or use memory.", dir, err);
                logf("note: SSD buffer not possible (%s) - using memory instead\n", err);
            }
        }
        if (!g_onDisk) {
            slab = (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)g_slabBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!slab) fatal("Could not allocate the %llu MB replay buffer. Choose a shorter clip or put the buffer on the SSD.", (unsigned long long)(g_slabBytes >> 20));
        }
        const uint64_t maxVideo = (uint64_t)(g_cfg.clip + 6) * (uint64_t)g_cfg.fps;
        const uint64_t maxAudio = (uint64_t)(g_cfg.clip + 6) * 50;      // 46.9 AAC frames per second per track
        const uint64_t maxPkts = maxVideo + maxAudio * (aud::MAX_TRACKS + 1);           // + the live mix while recording
        static_assert(aud::MAX_TRACKS + 2 <= Mp4Mux::MAX_TRACKS, "video + All sound + every recorded sound track must fit");
        if (!g_replay.init(slab, g_slabBytes, maxPkts, (int64_t)(g_cfg.clip + 2) * g_cfg.fps)) fatal("Could not allocate the replay index");
        if (!g_mp4.init(maxVideo, maxAudio, g_encW, g_encH, (uint32_t)g_cfg.fps)) fatal("Could not allocate the MP4 index tables");
        g_scratch = (uint8_t*)VirtualAlloc(nullptr, SCRATCH_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        InitializeCriticalSectionAndSpinCount(&g_replayLock, 2000);
        InitializeCriticalSection(&g_bufFileLock);
        g_evSave = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    } else if (!g_cfg.discard) {
        g_file = CreateFileW(g_cfg.out, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (g_file == INVALID_HANDLE_VALUE) fatal("Could not create the output file %ls (Windows error %lu)", g_cfg.out, GetLastError());
        FILE_IO_PRIORITY_HINT_INFO hint{ IoPriorityHintLow };
        SetFileInformationByHandle(g_file, FileIoPriorityHintInfo, &hint, sizeof hint);
        g_ring.init(16ull << 20);
        if (!g_cfg.raw) {
            if (!g_mp4.init((uint64_t)g_cfg.seconds * (uint64_t)g_cfg.fps, 0, g_encW, g_encH, (uint32_t)g_cfg.fps))
                fatal("Could not allocate the MP4 index tables");
            uint8_t hdr[64];
            DWORD hdrLen = Mp4Mux::writeFtyp(hdr, g_ps.av1), wr = 0;
            hdrLen += Mp4Mux::writeMdatHeader(hdr + hdrLen, 0);
            if (!WriteFile(g_file, hdr, hdrLen, &wr, nullptr) || wr != hdrLen) fatal("Could not write the MP4 header");
        }
    }
    // Sound: starts now so it is already running when the first video keyframe lands in the buffer.
    char audioDesc[96] = "no sound";
    if (g_cfg.replay && !g_cfg.noAudio) {
        aud::Config ac;
        ac.gamePid = g_cfg.gamePid;
        if (!g_cfg.window) ac.findGame = currentGamePid;    // whole screen: pick up whatever fullscreen game starts
        ac.mic = g_cfg.mic;
        ac.onPacket = audioPacket;
        ac.log = logf;
        ac.pauseEvent = g_cfg.child ? OpenEventW(SYNCHRONIZE, FALSE, ctl::kPauseEvent) : nullptr;
        ac.qpcFreq = g_qpf;
        const int nAudio = aud::start(ac);
        g_mp4.setName(1, "All sound");
        for (int i = 0; i < aud::MAX_TRACKS; i++) g_mp4.setName(i + 2, aud::kLabels[i]);
        if (nAudio > 0) {
            audioDesc[0] = 0;
            for (int i = 0; i < aud::MAX_TRACKS; i++) {
                if (!aud::g_tracks[i].active) continue;
                if (audioDesc[0]) strcat(audioDesc, " + ");
                strcat(audioDesc, aud::kLabels[i]);
            }
            strcat(audioDesc, nAudio > 1 ? " sound (separate tracks)" : " sound");
        } else strcpy(audioDesc, "no sound yet (the game, Spotify or Discord are not running)");
    }
    const double slabMb = (double)g_slabBytes / 1048576.0;
    const double ramBudget = g_cfg.replay ? 100.0 + slabMb : 150.0;
    initNvml();

    logf("  Graphics card : %ls\n", g_adapterName);
    logf("  NVENC API     : driver %u.%u, app %d.%d, %s mode\n", g_driverNvencVer >> 4, g_driverNvencVer & 0xF,
         NVENCAPI_MAJOR_VERSION, NVENCAPI_MINOR_VERSION, g_async ? "async" : "sync");
    if (g_encW != g_srcW || g_encH != g_srcH) logf("  Scaling       : %ux%u -> %ux%u on the GPU\n", g_srcW, g_srcH, g_encW, g_encH);
    logf("  Capture       : Windows Graphics Capture, monitor %ux%u, border %s, min-interval %s, cursor %s\n",
         g_srcW, g_srcH, g_borderOff ? "off" : "on (not supported here)", g_minIntervalSet ? "set" : "not available",
         g_cfg.cursor ? "on" : "off");
    if (g_useMf) logf("  Encoder       : Windows hardware encoder (%s)\n", mfe::s.name);
    logf("  Encode        : %s 8-bit %ux%u @ %d fps, preset P%d, VBR %d/%d Mbps, 1 s GOP, no B-frames\n",
         g_cfg.codec == 1 ? "AV1" : "HEVC", g_encW, g_encH, g_cfg.fps, g_cfg.preset, g_cfg.bitrateMbps, g_cfg.maxrateMbps);
    logf("  Timer         : %s\n", hiRes ? "high-resolution" : "1 ms fallback");
    if (g_cfg.replay) logf("  Audio         : %s, AAC 48 kHz stereo 160 kbps per track\n", audioDesc);
    logf("  Startup       : %.0f ms to ready\n", startupMs);
    if (g_cfg.replay) {
        logf("  Replay buffer : last %d s kept in RAM, %.0f MB slab (fills up over the first %d s)\n", g_cfg.clip, slabMb, g_cfg.clip + 2);
        logf("  RAM budget    : 100 MB + %.0f MB buffer = %.0f MB\n", slabMb, ramBudget);
        logf("  Clips go to   : %ls\n", g_outDir);
    }
    else if (g_cfg.discard) logf("  Output        : (discarded - soak test)\n");
    else logf("  Output        : %ls\n", g_cfg.out);
    if (g_hdrOn) logf("  NOTE: HDR is switched on for this monitor. This version records SDR only, so colours may look\n"
                      "        washed out or too bright in the file. HDR recording arrives in Milestone 5.\n");

    bool hotkeyOk = false;
    if (g_cfg.replay) {
        hotkeyOk = g_cfg.noHotkey || RegisterHotKey(nullptr, 1, g_cfg.hkMods | MOD_NOREPEAT, g_cfg.hkVk) != 0;
        if (g_cfg.child) {
            char st[200];
            if (g_encW != g_srcW || g_encH != g_srcH) snprintf(st, sizeof st, "Capturing %ux%u (scaled down from %ux%u) at %d fps, %s.", g_encW, g_encH, g_srcW, g_srcH, g_cfg.fps, audioDesc);
            else snprintf(st, sizeof st, "Capturing %ux%u at %d fps, %s.", g_encW, g_encH, g_cfg.fps, audioDesc);
            writeSmallFile(g_statPath, st);
        }
        if (!hotkeyOk)
            logf("\n  WARNING: Windows would not give Papyrus the hotkey %ls - another program already owns it.\n"
                 "           Close that program, or start Papyrus with a different hotkey (see script 1b).\n", g_cfg.hkText);
        logf("\nReplay buffer is running. Press %ls in any game to save the last %d seconds.\n", g_cfg.hkText, g_cfg.clip);
        logf("High beep = clip saved, low beep = save failed. Press Ctrl+C in this window to stop.\n");
        if (g_cfg.autosave) logf("(test mode: one clip will be saved automatically after %d s)\n", g_cfg.autosave);
    } else {
        for (int s = g_cfg.delay; s > 0 && !g_stop.load(); s--) {
            logf("\r  Recording starts in %d s - switch to your game now...   ", s);
            Sleep(1000);
        }
        logf("\n\nRecording %d s. Press Ctrl+C to stop early.\n", g_cfg.seconds);
    }
    logf("  time |  src fps | enc fps | repeat | skip | late | drop | latency ms avg/max |   Mbps |  CPU %% | RAM MB | NVENC %% | app GPU: 3D / enc / other%s\n",
         g_cfg.replay ? " | buffer" : "");

    HANDLE hSave = g_cfg.replay ? CreateThread(nullptr, 0, saveThread, nullptr, 0, nullptr) : nullptr;
    HANDLE hWriter = (g_cfg.discard || g_cfg.replay) ? nullptr : CreateThread(nullptr, 0, writerThread, nullptr, 0, nullptr);
#ifdef PAPYRUS_TEST_FEED
    HANDLE hOutput = nullptr, hCapture = CreateThread(nullptr, 0, feedThread, nullptr, 0, nullptr);
#else
    HANDLE hOutput = CreateThread(nullptr, 0, outputThread, nullptr, 0, nullptr);
    initGpuCounters();
    HANDLE hCapture = CreateThread(nullptr, 0, captureThread, nullptr, 0, nullptr);
#endif
    if (!g_cfg.child || (saveNotifyMode() & 1)) Beep(880, 120);   // buffer started (the hidden worker follows the sound setting)

    // Stats loop (this thread does nothing else)
    const int ncpu = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    const int64_t runStart = qpc();
    int64_t lastQpc = runStart, lastCpu = processCpu100ns();
    const int64_t cpuStart = lastCpu;
    uint64_t lSkip = 0, lNew = 0, lRep = 0, lDone = 0, lLate = 0, lDrop = 0, lBytes = 0;
    double peakRam = 0, sumNvenc = 0, sum3d = 0, sumVe = 0, peak3d = 0;
    int nNvenc = 0, nGpu = 0, sec = 0;
    bool ramExact = true;
    const int interval = g_cfg.replay ? 10 : 1;          // seconds between table rows
    bool autosaved = false;
    // Worker mode: the control window asks us to stop or save through named events, and we stop if it disappears.
    HANDLE hCtlStop = nullptr, hCtlSave = nullptr, hParent = nullptr, hRecord = nullptr;
    if (g_cfg.child) {
        hCtlStop = OpenEventW(SYNCHRONIZE, FALSE, ctl::kStopEvent);
        hCtlSave = OpenEventW(SYNCHRONIZE, FALSE, ctl::kSaveEvent);
        g_evPause = OpenEventW(SYNCHRONIZE, FALSE, ctl::kPauseEvent);
        g_evRec = OpenEventW(SYNCHRONIZE, FALSE, ctl::kRecEvent);
        g_evRecActive = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, ctl::kRecActiveEvent);
        g_evRecQuit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        swprintf(g_recResult, MAX_PATH, L"%ls\\record-result.txt", dataDir);
        if (g_cfg.replay && g_evRec && g_evRecActive && g_evRecQuit) hRecord = CreateThread(nullptr, 0, recordThread, nullptr, 0, nullptr);
        if (g_cfg.parentPid) hParent = OpenProcess(SYNCHRONIZE, FALSE, g_cfg.parentPid);
    }
    // Waits `ms`, handling the save hotkey meanwhile. Returns true when the capture thread has finished.
    auto pump = [&](DWORD ms) {
        const int64_t deadline = qpc() + (int64_t)ms * g_qpf / 1000;
        for (;;) {
            if (g_cfg.autosave && !autosaved && qpcMs(qpc() - runStart) >= g_cfg.autosave * 1000.0) { autosaved = true; SetEvent(g_evSave); }
            const int64_t rem = deadline - qpc();
            if (rem <= 0) return false;
            DWORD wait = (DWORD)(rem * 1000 / g_qpf) + 1;
            if (wait > 250) wait = 250;
            HANDLE hs[4];
            DWORD n = 0;
            hs[n++] = hCapture;
            const DWORD iStop = hCtlStop ? n : 99;   if (hCtlStop) hs[n++] = hCtlStop;
            const DWORD iSave = hCtlSave ? n : 99;   if (hCtlSave) hs[n++] = hCtlSave;
            const DWORD iParent = hParent ? n : 99;  if (hParent) hs[n++] = hParent;
            const DWORD r = MsgWaitForMultipleObjects(n, hs, FALSE, wait, QS_ALLINPUT);
            if (r == WAIT_OBJECT_0) return true;
            if (r == WAIT_OBJECT_0 + iStop) { g_stop.store(true); hCtlStop = nullptr; }
            else if (r == WAIT_OBJECT_0 + iParent) { g_stop.store(true); hParent = nullptr; }
            else if (r == WAIT_OBJECT_0 + iSave) { if (g_evSave) SetEvent(g_evSave); }
            else if (r == WAIT_OBJECT_0 + n) {
                MSG m;
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
                    if (m.message == WM_HOTKEY && g_evSave) SetEvent(g_evSave);
            }
        }
    };
    while (!g_captureDone.load()) {
        if (pump((DWORD)interval * 1000)) break;
        sec += interval;
        const int64_t t = qpc(), cpu = processCpu100ns();
        const double wall = (double)(t - lastQpc) / (double)g_qpf;
        const double cpuPct = (double)(cpu - lastCpu) / 1e7 / wall / ncpu * 100.0;
        lastQpc = t; lastCpu = cpu;
        const uint64_t cNew = a_newFrames.load(), cRep = a_repeats.load(), cDone = a_completed.load(),
                       cLate = a_lateTicks.load(), cDrop = a_droppedTicks.load(), cBytes = a_bytes.load();
        const int64_t encSum = a_encTicksSum.exchange(0), encMax = a_encTicksMax.exchange(0);
        const uint64_t dDone = cDone - lDone;
        const double ram = privateWorkingSetMb(&ramExact);
        if (ram > peakRam) peakRam = ram;
        const int nv = nvencUtil();
        if (nv >= 0) { sumNvenc += nv; nNvenc++; }
        double g3 = 0, gve = 0, goth = 0;
        const bool gpuOk = gpuEngineUsage(&g3, &gve, &goth);
        if (gpuOk && sec > interval) { sum3d += g3; sumVe += gve; nGpu++; if (g3 > peak3d) peak3d = g3; }
        char gpuTxt[64];
        if (gpuOk) snprintf(gpuTxt, sizeof gpuTxt, "%4.1f / %4.1f / %4.1f", g3, gve, goth);
        else snprintf(gpuTxt, sizeof gpuTxt, "n/a");
        char nvTxt[16];
        if (nv >= 0) snprintf(nvTxt, sizeof nvTxt, "%3d", nv); else snprintf(nvTxt, sizeof nvTxt, "n/a");
        const uint64_t cSkip = a_srcSkipped.load();
        char bufTxt[48] = "";
        if (g_cfg.replay) {
            EnterCriticalSection(&g_replayLock);
            const uint64_t pk = g_replay.count(), by = g_replay.bytes();
            LeaveCriticalSection(&g_replayLock);
            snprintf(bufTxt, sizeof bufTxt, " | %.0f s, %.0f MB", (double)pk / g_cfg.fps, (double)by / 1048576.0);
        }
        logf(" %4ds | %8.1f | %7.1f | %6llu | %4llu | %4llu | %4llu | %8.2f / %6.2f | %6.1f | %6.2f | %6.1f | %7s | %s%s\n",
             sec, (double)(cNew - lNew) / wall, (double)dDone / wall,
             (unsigned long long)(cRep - lRep), (unsigned long long)(cSkip - lSkip), (unsigned long long)(cLate - lLate), (unsigned long long)(cDrop - lDrop),
             dDone ? qpcMs(encSum) / (double)dDone : 0.0, qpcMs(encMax),
             (double)(cBytes - lBytes) * 8.0 / 1e6 / wall, cpuPct, ram, nvTxt, gpuTxt, bufTxt);
        lSkip = cSkip; lNew = cNew; lRep = cRep; lDone = cDone; lLate = cLate; lDrop = cDrop; lBytes = cBytes;
    }
    WaitForSingleObject(hCapture, INFINITE);
    const double runSeconds = (double)(qpc() - runStart) / (double)g_qpf;
    const double cpuAvg = (double)(processCpu100ns() - cpuStart) / 1e7 / runSeconds / ncpu * 100.0;

    // Drain the encoder, then flush it
#ifdef PAPYRUS_TEST_FEED
    (void)hOutput;
#else
    if (g_useMf) {
        g_outputQuit.store(true);
        mfe::drain();                                    // the output thread ends once everything is out
        WaitForSingleObject(hOutput, 5000);
    } else {
    while (a_completed.load() < a_submitted.load()) Sleep(1);
    g_outputQuit.store(true);
    ReleaseSemaphore(g_semWork, 1, nullptr);
    WaitForSingleObject(hOutput, 5000);
    static NV_ENC_PIC_PARAMS eos;
    memset(&eos, 0, sizeof eos);
    eos.version = NV_ENC_PIC_PARAMS_VER;
    eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    eos.completionEvent = g_async ? g_evEos : nullptr;
    g_nv.nvEncEncodePicture(g_enc, &eos);
    if (g_async) WaitForSingleObject(g_evEos, 1000);
    }
#endif
    if (hWriter) {
        g_writerQuit.store(true);
        SetEvent(g_ring.evData);
        WaitForSingleObject(hWriter, 30000);
        if (!g_cfg.raw) {
            // Finish the MP4: append the index, then fill in the size of the video data box
            const uint64_t dataStart = (uint64_t)Mp4Mux::FTYP_LEN + Mp4Mux::MDAT_HDR_LEN;
            const uint32_t moovLen = g_mp4.buildMoov(g_ps, dataStart);
            DWORD wr = 0;
            LARGE_INTEGER pos;
            if (!moovLen) logf("warning: no frames were written, the .mp4 will not play\n");
            else {
                pos.QuadPart = (LONGLONG)(dataStart + g_mp4.dataBytes);
                SetFilePointerEx(g_file, pos, nullptr, FILE_BEGIN);
                if (!WriteFile(g_file, g_mp4.moov, moovLen, &wr, nullptr) || wr != moovLen) fatal("Could not write the MP4 index");
                uint8_t mh[16];
                Mp4Mux::writeMdatHeader(mh, g_mp4.dataBytes);
                pos.QuadPart = Mp4Mux::FTYP_LEN;
                SetFilePointerEx(g_file, pos, nullptr, FILE_BEGIN);
                WriteFile(g_file, mh, sizeof mh, &wr, nullptr);
            }
            if (g_mp4.overflow) logf("warning: %llu frames did not fit the MP4 index\n", (unsigned long long)g_mp4.overflow);
        }
        CloseHandle(g_file);
    }
    if (hRecord) {                                       // finish a running recording before anything it needs goes away
        SetEvent(g_evRecQuit);
        WaitForSingleObject(hRecord, 120000);
    }
    aud::stop();
    if (hSave) {
        g_saveQuit.store(true);
        SetEvent(g_evSave);
        WaitForSingleObject(hSave, 10000);
        UnregisterHotKey(nullptr, 1);
    }
    if (!g_cfg.child || (saveNotifyMode() & 1)) Beep(660, 120);

#ifndef PAPYRUS_TEST_FEED
    destroyEncoder();
#endif

    // Summary against the budgets
    const bool openEnded = g_cfg.replay && !g_cfg.secondsSet;
    const uint64_t expected = (uint64_t)g_cfg.seconds * (uint64_t)g_cfg.fps;
    const uint64_t encoded = a_completed.load();
    const uint64_t dropped = a_droppedTicks.load();
    const bool stoppedEarly = g_stop.load();
    const double encAvgAll = encoded ? qpcMs(a_encTicksTotal.load()) / (double)encoded : 0.0;
    const double budgetMs = 1000.0 / g_cfg.fps;
    const double mbps = encoded ? (double)a_bytes.load() * 8.0 / 1e6 / ((double)encoded / g_cfg.fps) : 0;
    auto verdict = [](bool ok) { return ok ? "PASS" : "FAIL"; };

    logf("\n================ Papyrus %s result ================\n", g_cfg.replay ? "replay" : "recording");
    if (openEnded) logf("  Frames encoded        : %llu over %.0f s\n", (unsigned long long)encoded, runSeconds);
    else logf("  Frames encoded        : %llu of %llu expected%s   %s\n", (unsigned long long)encoded, (unsigned long long)expected,
              stoppedEarly ? " (stopped early)" : "", stoppedEarly ? "n/a" : verdict(encoded == expected));
    if (g_cfg.replay) logf("  Clips saved           : %llu   failed: %llu   %s\n", (unsigned long long)a_clipsSaved.load(),
                           (unsigned long long)a_clipsFailed.load(), verdict(a_clipsFailed.load() == 0));
    if (g_cfg.replay && !hotkeyOk) logf("  Hotkey                : %ls could NOT be registered   FAIL\n", g_cfg.hkText);
    logf("  Dropped ticks         : %llu   %s\n", (unsigned long long)dropped, verdict(dropped == 0));
    logf("  Late ticks (>half)    : %llu   (worst %.2f ms late)\n", (unsigned long long)a_lateTicks.load(), qpcMs(a_lateMaxTicks.load()));
    logf("  New source frames     : %llu   repeated (screen unchanged): %llu   source frames skipped (game faster than %d fps): %llu\n",
         (unsigned long long)a_newFrames.load(), (unsigned long long)a_repeats.load(), g_cfg.fps, (unsigned long long)a_srcSkipped.load());
    logf("  Keyframes (IDR)       : %llu   (expect about %d)\n", (unsigned long long)a_keyframes.load(),
         (int)((encoded + (uint64_t)g_cfg.fps - 1) / (uint64_t)g_cfg.fps));
    logf("  Capture-to-packet lag : avg %.2f ms, worst %.2f ms   (includes waiting behind the game for GPU time; information only)\n",
         encAvgAll, qpcMs(a_encTicksMaxAll.load()));
    if (nNvenc) {
        const double busy = sumNvenc / nNvenc;
        logf("  Encoder busy          : %.0f %% of the time = about %.2f ms per frame   budget <= 70 %% (%.2f ms)   %s\n",
             busy, busy / 100.0 * budgetMs, budgetMs * 0.7, verdict(busy <= 70.0));
    } else logf("  Encoder busy          : not available (NVML not found)\n");
    logf("  Encoder stalls        : %llu slot waits, %llu disk-buffer waits   %s\n", (unsigned long long)a_slotStalls.load(),
         (unsigned long long)a_ringStalls.load(), verdict(a_slotStalls.load() == 0 && a_ringStalls.load() == 0));
    logf("  Average bitrate       : %.1f Mbps   (%.1f MB)\n", mbps, (double)a_bytes.load() / 1048576.0);
    logf("  CPU average           : %.2f %% of total CPU (%d logical cores)   budget <= 2.00   %s\n", cpuAvg, ncpu, verdict(cpuAvg <= 2.0));
    logf("  RAM peak (%s) : %.1f MB   budget <= %.0f%s   %s\n", ramExact ? "private working set" : "working set       ",
         peakRam, ramBudget, g_cfg.replay ? " (100 + buffer)" : "", verdict(peakRam <= ramBudget));
    if (g_cfg.replay && g_onDisk) logf("  Replay buffer                 : on the SSD (%llu MB file, %llu MB in memory, disk waits %llu)\n",
                                       (unsigned long long)(g_disk.cap >> 20), (unsigned long long)(g_disk.stageCap >> 20), (unsigned long long)g_disk.stalls.load());
    else if (g_cfg.replay) logf("  Engine RAM without the buffer : about %.1f MB\n", peakRam - (double)(g_replay.byteHead < g_slabBytes ? g_replay.byteHead : g_slabBytes) / 1048576.0);
    if (nGpu) logf("  App GPU 3D usage      : avg %.2f %%, peak %.2f %%   budget <= 3.00 avg   %s\n", sum3d / nGpu, peak3d, verdict(sum3d / nGpu <= 3.0));
    else logf("  App GPU 3D usage      : not available here - read it from Task Manager (see the test list)\n");
    if (nGpu) logf("  App video-encode load : avg %.1f %% (this is the NVENC block doing the work - expected to be high)\n", sumVe / nGpu);
    logf("  Capture path          : Windows Graphics Capture%s\n", g_copyPath ? " + GPU copy fallback" : ", zero-copy");
    if (!g_cfg.discard && !g_cfg.replay) logf("  File                  : %ls\n", g_cfg.out);
    logf("  Log                   : %ls\n", logPath);
    logf("============================================================\n");
    if (g_log) fclose(g_log);
    pauseIfAsked();
    return 0;
}

// Papyrus - video encoding through Windows' own hardware encoders (Media Foundation).
// AMD (AMF), Intel (Quick Sync) and NVIDIA all ship hardware HEVC / AV1 encoders as Media Foundation transforms,
// so one path covers every vendor. Frames never leave the GPU: the encoder reads the same NV12 textures the
// video processor writes, through the D3D11 device it shares with Papyrus. Used when there is no NVIDIA card
// (or when chosen in Settings); NVENC stays the direct path on NVIDIA.
//
// The transform is asynchronous: it asks for input (NeedInput) and announces output (HaveOutput) through events.
// Recording: the output thread runs runEvents() (it gets every event, hands out packets and counts the input
// requests); the capture thread calls submit(), which waits for an input request. Black frames for the editor:
// encodeAll() does both in one thread.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <codecapi.h>
#include <vector>
#include <algorithm>
#include <dxgi.h>
#include <cstdint>
#include <cstdio>
#include "av1.h"

namespace mfe {

// {1d39518c-e220-4da8-a07f-ba172552d6b1}: which graphics adapter a hardware encoder belongs to
static const GUID kAdapterLuid = { 0x1d39518c, 0xe220, 0x4da8, { 0xa0, 0x7f, 0xba, 0x17, 0x25, 0x52, 0xd6, 0xb1 } };
// 'AV01'
static const GUID kAv1 = { 0x31305641, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

typedef void (*PacketFn)(const uint8_t* data, uint32_t size, bool key, int64_t frameIndex);

struct State {
    IMFTransform*           mft = nullptr;
    IMFMediaEventGenerator* events = nullptr;
    ICodecAPI*              api = nullptr;
    IMFDXGIDeviceManager*   manager = nullptr;
    HANDLE                  semNeed = nullptr;     // one count per input the encoder asked for
    HANDLE                  evDrained = nullptr;
    bool                    providesSamples = true;
    IMFSample*              outSample = nullptr;   // when the encoder wants us to supply output samples
    DWORD                   outSize = 0;
    std::vector<IMFSample*> inSamples;             // one per input texture, made once and reused
    int                     fps = 60;
    bool                    av1 = false;
    std::vector<uint8_t>    seqHeader;             // HEVC VPS/SPS/PPS (Annex-B) or the AV1 sequence header OBU
    std::vector<uint8_t>    joined;                // keyframe with the sequence header put in front, when missing
    char                    name[128] = "";
};
static State s;

static void release() {
    for (IMFSample* x : s.inSamples) if (x) x->Release();
    s.inSamples.clear();
    if (s.outSample) { s.outSample->Release(); s.outSample = nullptr; }
    if (s.api) { s.api->Release(); s.api = nullptr; }
    if (s.events) { s.events->Release(); s.events = nullptr; }
    if (s.mft) {
        IMFShutdown* sd = nullptr;
        if (SUCCEEDED(s.mft->QueryInterface(IID_PPV_ARGS(&sd)))) { sd->Shutdown(); sd->Release(); }
        s.mft->Release(); s.mft = nullptr;
    }
    if (s.manager) { s.manager->Release(); s.manager = nullptr; }
    if (s.semNeed) { CloseHandle(s.semNeed); s.semNeed = nullptr; }
    if (s.evDrained) { CloseHandle(s.evDrained); s.evDrained = nullptr; }
    s.seqHeader.clear();
}

static void setU32(const GUID& key, ULONG v) {
    if (!s.api) return;
    VARIANT var; VariantInit(&var);
    var.vt = VT_UI4; var.ulVal = v;
    s.api->SetValue(&key, &var);                   // not every encoder knows every setting: carry on either way
}
static void setBool(const GUID& key, bool v) {
    if (!s.api) return;
    VARIANT var; VariantInit(&var);
    var.vt = VT_BOOL; var.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    s.api->SetValue(&key, &var);
}

// Opens the hardware encoder of the adapter `luid` for width x height at fps, average / peak bitrate in kbps,
// HEVC or AV1, fed from the given NV12 textures. err gets a reason on failure.
static bool init(ID3D11Device* dev, LUID luid, uint32_t width, uint32_t height, int fps, uint32_t kbps, uint32_t maxKbps,
                 bool av1, ID3D11Texture2D* const* textures, int nTextures, char* err, size_t errCap) {
    release();
    s.fps = fps;
    s.av1 = av1;
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    // 1. The hardware encoders for this codec. On a PC with two graphics chips (an NVIDIA or AMD card plus the
    //    processor's own graphics) each has its own, and only the one on the card that renders our frames can
    //    read them. Ask Windows for that card's encoders (MFTEnum2, Windows 10 1703+); otherwise list them all
    //    and try the ones from the same maker first.
    MFT_REGISTER_TYPE_INFO in{ MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO out{ MFMediaType_Video, av1 ? kAv1 : MFVideoFormat_HEVC };
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = E_FAIL;
    typedef HRESULT(WINAPI * Enum2Fn)(GUID, UINT32, const MFT_REGISTER_TYPE_INFO*, const MFT_REGISTER_TYPE_INFO*, IMFAttributes*, IMFActivate***, UINT32*);
    if (auto enum2 = (Enum2Fn)GetProcAddress(GetModuleHandleW(L"mfplat.dll"), "MFTEnum2")) {
        IMFAttributes* filter = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&filter, 1))) {
            filter->SetBlob(kAdapterLuid, (const UINT8*)&luid, sizeof luid);
            hr = enum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, filter, &acts, &count);
            filter->Release();
        }
    }
    if (FAILED(hr) || !count) {
        if (acts) CoTaskMemFree(acts);
        acts = nullptr; count = 0;
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &acts, &count);
    }
    if (FAILED(hr) || !count) { snprintf(err, errCap, "this graphics card has no Windows hardware %s encoder", av1 ? "AV1" : "HEVC"); return false; }

    UINT vendor = 0;                                        // our card's maker, e.g. 10DE NVIDIA, 1002 AMD, 8086 Intel
    {
        IDXGIDevice* dx = nullptr; IDXGIAdapter* ad = nullptr;
        if (SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx)) && SUCCEEDED(dx->GetAdapter(&ad))) {
            DXGI_ADAPTER_DESC d{}; ad->GetDesc(&d); vendor = d.VendorId; ad->Release();
        }
        if (dx) dx->Release();
    }
    wchar_t ven[16];
    swprintf(ven, 16, L"VEN_%04X", vendor);
    std::vector<std::pair<int, UINT32>> order;              // (score, index): same card first, then same maker, then the rest
    for (UINT32 i = 0; i < count; i++) {
        int score = 0;
        UINT8 blob[sizeof(LUID)]; UINT32 got = 0;
        if (SUCCEEDED(acts[i]->GetBlob(kAdapterLuid, blob, sizeof blob, &got)) && got == sizeof(LUID) && !memcmp(blob, &luid, sizeof(LUID))) score += 2;
        WCHAR* v = nullptr; UINT32 vl = 0;
        if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_ENUM_HARDWARE_VENDOR_ID_Attribute, &v, &vl))) {
            if (_wcsnicmp(v, ven, 8) == 0) score += 1;
            CoTaskMemFree(v);
        }
        order.push_back({ -score, i });
    }
    std::sort(order.begin(), order.end());

    // 2. Try them in that order until one takes our device: asynchronous mode, then our D3D11 device
    char tried[400] = "";
    for (auto& o : order) {
        IMFActivate* a = acts[o.second];
        char name[128] = "an encoder";
        WCHAR* friendly = nullptr; UINT32 flen = 0;
        if (SUCCEEDED(a->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &flen))) {
            WideCharToMultiByte(CP_UTF8, 0, friendly, -1, name, sizeof name, nullptr, nullptr);
            CoTaskMemFree(friendly);
        }
        const char* step = "start";
        hr = a->ActivateObject(IID_PPV_ARGS(&s.mft));
        if (SUCCEEDED(hr)) {
            IMFAttributes* attrs = nullptr;
            if (SUCCEEDED(s.mft->GetAttributes(&attrs))) { attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE); attrs->Release(); }
            UINT token = 0;
            step = "share the graphics device";
            if (!s.manager) { hr = MFCreateDXGIDeviceManager(&token, &s.manager); if (SUCCEEDED(hr)) hr = s.manager->ResetDevice(dev, token); }
            if (SUCCEEDED(hr)) { step = "use the graphics device"; hr = s.mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)s.manager); }
        }
        if (SUCCEEDED(hr)) { strncpy(s.name, name, sizeof s.name - 1); break; }
        size_t at = strlen(tried);
        snprintf(tried + at, sizeof tried - at, "%s%s could not %s (0x%08lX)", at ? "; " : "", name, step, (unsigned long)hr);
        if (s.mft) { a->ShutdownObject(); s.mft->Release(); s.mft = nullptr; }
    }
    for (UINT32 i = 0; i < count; i++) acts[i]->Release();
    CoTaskMemFree(acts);
    if (!s.mft) { snprintf(err, errCap, "no Windows hardware encoder accepted this graphics card's frames: %s", tried); release(); return false; }
    static const GUID kIidCodecApi = { 0x901db4c7, 0x31ce, 0x41a2, { 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda } };
    s.mft->QueryInterface(kIidCodecApi, (void**)&s.api);
    if (FAILED(s.mft->QueryInterface(IID_PPV_ARGS(&s.events)))) { snprintf(err, errCap, "the Windows encoder is not asynchronous"); release(); return false; }

    // 3. Settings first (some encoders read them when the types are set): no B-frames, a keyframe every second,
    //    peak-constrained VBR like NVENC, low latency
    setU32(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR);
    setU32(CODECAPI_AVEncCommonMeanBitRate, kbps * 1000);
    setU32(CODECAPI_AVEncCommonMaxBitRate, maxKbps * 1000);
    setU32(CODECAPI_AVEncMPVGOPSize, (ULONG)fps);
    setU32(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setBool(CODECAPI_AVLowLatencyMode, true);

    // 4. Output type, then input type
    IMFMediaType* ot = nullptr;
    MFCreateMediaType(&ot);
    ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    ot->SetGUID(MF_MT_SUBTYPE, av1 ? kAv1 : MFVideoFormat_HEVC);
    ot->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000);
    MFSetAttributeSize(ot, MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(ot, MF_MT_FRAME_RATE, (UINT32)fps, 1);
    MFSetAttributeRatio(ot, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    ot->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (!av1) ot->SetUINT32(MF_MT_MPEG2_PROFILE, 1);   // eAVEncH265VProfile_Main_420_8
    hr = s.mft->SetOutputType(0, ot, 0);
    ot->Release();
    if (FAILED(hr)) { snprintf(err, errCap, "the Windows encoder refused %ux%u at %d fps (0x%08lX)", width, height, fps, (unsigned long)hr); release(); return false; }
    IMFMediaType* it = nullptr;
    MFCreateMediaType(&it);
    it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(it, MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(it, MF_MT_FRAME_RATE, (UINT32)fps, 1);
    MFSetAttributeRatio(it, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = s.mft->SetInputType(0, it, 0);
    it->Release();
    if (FAILED(hr)) { snprintf(err, errCap, "the Windows encoder refused NV12 input (0x%08lX)", (unsigned long)hr); release(); return false; }

    MFT_OUTPUT_STREAM_INFO osi{};
    s.mft->GetOutputStreamInfo(0, &osi);
    s.providesSamples = (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    if (!s.providesSamples) {                          // rare for hardware encoders: one reusable output sample
        s.outSize = osi.cbSize ? osi.cbSize : width * height * 2;
        IMFMediaBuffer* b = nullptr;
        MFCreateMemoryBuffer(s.outSize, &b);
        MFCreateSample(&s.outSample);
        s.outSample->AddBuffer(b);
        b->Release();
    }

    // 5. One input sample per texture, made once
    for (int i = 0; i < nTextures; i++) {
        IMFMediaBuffer* b = nullptr;
        IMFSample* smp = nullptr;
        if (FAILED(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), textures[i], 0, FALSE, &b)) || FAILED(MFCreateSample(&smp))) {
            if (b) b->Release();
            snprintf(err, errCap, "could not wrap a GPU texture for the encoder"); release(); return false;
        }
        smp->AddBuffer(b);
        b->Release();
        s.inSamples.push_back(smp);
    }

    // Sequence header, if the encoder already knows it (else it arrives with the first keyframe)
    IMFMediaType* cur = nullptr;
    if (SUCCEEDED(s.mft->GetOutputCurrentType(0, &cur))) {
        UINT32 len = 0;
        if (SUCCEEDED(cur->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &len)) && len) {
            s.seqHeader.resize(len);
            cur->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, s.seqHeader.data(), len, nullptr);
            if (av1 && len > 4 && s.seqHeader[0] == 0x81) s.seqHeader.erase(s.seqHeader.begin(), s.seqHeader.begin() + 4);  // av1C: keep the OBUs
        }
        cur->Release();
    }

    s.semNeed = CreateSemaphoreW(nullptr, 0, 0x7fffffff, nullptr);
    s.evDrained = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    s.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

// Does this keyframe already carry its sequence header? (HEVC: a VPS NAL; AV1: a sequence header OBU)
static bool hasSeqHeader(const uint8_t* p, uint32_t n) {
    if (s.av1) return av1::sampleHasSeqHeader(p, n);
    for (uint32_t i = 0; i + 4 < n; i++)
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && ((p[i + 3] >> 1) & 0x3F) == 32) return true;
    return false;
}

// One finished packet out of the encoder.
static bool takeOutput(PacketFn onPacket) {
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = 0;
    ob.pSample = s.providesSamples ? nullptr : s.outSample;
    DWORD status = 0;
    HRESULT hr = s.mft->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {          // the encoder settled its output type: take it as offered
        IMFMediaType* t = nullptr;
        if (SUCCEEDED(s.mft->GetOutputAvailableType(0, 0, &t))) { s.mft->SetOutputType(0, t, 0); t->Release(); }
        return true;
    }
    if (FAILED(hr) || !ob.pSample) return SUCCEEDED(hr) || hr == MF_E_TRANSFORM_NEED_MORE_INPUT;
    IMFMediaBuffer* buf = nullptr;
    if (SUCCEEDED(ob.pSample->ConvertToContiguousBuffer(&buf))) {
        BYTE* data = nullptr; DWORD len = 0;
        if (SUCCEEDED(buf->Lock(&data, nullptr, &len)) && len) {
            const bool key = MFGetAttributeUINT32(ob.pSample, MFSampleExtension_CleanPoint, FALSE) != 0;
            LONGLONG t = 0;
            ob.pSample->GetSampleTime(&t);
            const int64_t frame = (int64_t)((t * s.fps + 5000000) / 10000000);
            if (key && !hasSeqHeader(data, len)) {
                if (s.seqHeader.empty()) {                 // learn it from the output type, now that it exists
                    IMFMediaType* cur = nullptr;
                    if (SUCCEEDED(s.mft->GetOutputCurrentType(0, &cur))) {
                        UINT32 sl = 0;
                        if (SUCCEEDED(cur->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &sl)) && sl) {
                            s.seqHeader.resize(sl);
                            cur->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, s.seqHeader.data(), sl, nullptr);
                            if (s.av1 && sl > 4 && s.seqHeader[0] == 0x81) s.seqHeader.erase(s.seqHeader.begin(), s.seqHeader.begin() + 4);
                        }
                        cur->Release();
                    }
                }
                // every keyframe carries its sequence header, as NVENC's do: clips cut anywhere stay playable
                s.joined.assign(s.seqHeader.begin(), s.seqHeader.end());
                s.joined.insert(s.joined.end(), data, data + len);
                onPacket(s.joined.data(), (uint32_t)s.joined.size(), true, frame);
            } else {
                onPacket(data, len, key, frame);
            }
            buf->Unlock();
        }
        buf->Release();
    }
    if (s.providesSamples) ob.pSample->Release();
    return true;
}

// Recording, output thread: handles every encoder event until the stream is drained (after drain()) or it fails.
static bool runEvents(PacketFn onPacket) {
    for (;;) {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(s.events->GetEvent(0, &ev))) return false;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        HRESULT st = S_OK;
        ev->GetStatus(&st);
        ev->Release();
        if (FAILED(st)) return false;
        if (type == METransformNeedInput) ReleaseSemaphore(s.semNeed, 1, nullptr);
        else if (type == METransformHaveOutput) { if (!takeOutput(onPacket)) return false; }
        else if (type == METransformDrainComplete) { SetEvent(s.evDrained); return true; }
    }
}

// Recording, capture thread: hands texture `slot` (already filled) to the encoder as frame `frameIndex`.
// Waits up to 2 s for the encoder to ask for input. Returns false if it never does.
static bool submit(int slot, int64_t frameIndex, bool forceKey) {
    if (WaitForSingleObject(s.semNeed, 2000) != WAIT_OBJECT_0) return false;
    IMFSample* smp = s.inSamples[(size_t)slot];
    smp->SetSampleTime(frameIndex * 10000000 / s.fps);
    smp->SetSampleDuration(10000000 / s.fps);
    if (forceKey) setU32(CODECAPI_AVEncVideoForceKeyFrame, 1);
    return SUCCEEDED(s.mft->ProcessInput(0, smp, 0));
}

// End of recording: asks for everything still inside; runEvents() returns once it is all out.
static void drain() {
    if (!s.mft) return;
    s.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    s.mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
}

// Editor black frames: feeds `frames` frames (round the first `slots` textures, all already filled) and collects
// every packet, all in this thread.
static bool encodeAll(int slots, int frames, PacketFn onPacket) {
    int fed = 0;
    for (;;) {
        IMFMediaEvent* ev = nullptr;
        if (FAILED(s.events->GetEvent(0, &ev))) return false;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        ev->Release();
        if (type == METransformNeedInput) {
            if (fed < frames) {
                IMFSample* smp = s.inSamples[(size_t)(fed % slots)];
                smp->SetSampleTime((int64_t)fed * 10000000 / s.fps);
                smp->SetSampleDuration(10000000 / s.fps);
                if (FAILED(s.mft->ProcessInput(0, smp, 0))) return false;
                if (++fed == frames) drain();
            }
        } else if (type == METransformHaveOutput) {
            if (!takeOutput(onPacket)) return false;
        } else if (type == METransformDrainComplete) {
            return true;
        }
    }
}

} // namespace mfe

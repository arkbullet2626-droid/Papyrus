// Papyrus - AV1 for MP4.
// NVENC's AV1 output is a "low overhead" OBU stream: every temporal unit (one frame) starts with a temporal delimiter
// OBU, and each keyframe carries the sequence header (repeatSeqHdr). MP4 samples must not contain temporal
// delimiters, and the track header (av1C) needs the sequence header plus a few fields read out of it.
// Platform-neutral on purpose (plain C++), so it is tested off-Windows.
#pragma once
#include <cstdint>
#include <cstring>

namespace av1 {

enum { OBU_SEQUENCE_HEADER = 1, OBU_TEMPORAL_DELIMITER = 2, OBU_PADDING = 15 };

// One OBU at p[0..n). Returns false if it is malformed. *total = header + payload bytes,
// *payload / *payloadLen = the OBU's contents, *type = its type.
static inline bool readObu(const uint8_t* p, uint32_t n, uint32_t* total, uint32_t* type, const uint8_t** payload, uint32_t* payloadLen) {
    if (n < 1 || (p[0] & 0x80)) return false;                     // forbidden bit
    *type = (p[0] >> 3) & 0x0F;
    const bool ext = (p[0] & 0x04) != 0, hasSize = (p[0] & 0x02) != 0;
    uint32_t pos = 1 + (ext ? 1u : 0u);
    if (pos > n) return false;
    uint64_t size = 0;
    if (hasSize) {
        for (int i = 0; i < 8; i++) {
            if (pos >= n) return false;
            const uint8_t b = p[pos++];
            size |= (uint64_t)(b & 0x7F) << (7 * i);
            if (!(b & 0x80)) break;
        }
    } else {
        size = n - pos;                                            // last OBU without a size runs to the end
    }
    if (pos + size > n) return false;
    *payload = p + pos;
    *payloadLen = (uint32_t)size;
    *total = pos + (uint32_t)size;
    return true;
}

// Keeps the first sequence header OBU (whole OBU, header included).
struct SeqHeader {
    enum { MAX = 1024 };
    uint8_t  obu[MAX];
    uint32_t len = 0;
};

// Writes one temporal unit as an MP4 sample: temporal delimiters and padding are dropped, everything else
// (sequence header on keyframes, frame OBUs) is copied as it is. The first sequence header is saved in `seq`.
// Returns the bytes handed to sink, 0 if the unit could not be read (then nothing is emitted).
template <class Sink>
static inline uint32_t toSample(const uint8_t* p, uint32_t n, SeqHeader& seq, Sink&& sink) {
    // check the whole unit first, so a broken one is skipped instead of half written
    for (uint32_t at = 0; at < n;) {
        uint32_t total, type, plen; const uint8_t* pl;
        if (!readObu(p + at, n - at, &total, &type, &pl, &plen)) return 0;
        at += total;
    }
    uint32_t out = 0;
    for (uint32_t at = 0; at < n;) {
        uint32_t total = 0, type = 0, plen = 0; const uint8_t* pl = nullptr;
        readObu(p + at, n - at, &total, &type, &pl, &plen);
        if (type == OBU_SEQUENCE_HEADER && !seq.len && total <= SeqHeader::MAX) { memcpy(seq.obu, p + at, total); seq.len = total; }
        if (type != OBU_TEMPORAL_DELIMITER && type != OBU_PADDING) { sink(p + at, total); out += total; }
        at += total;
    }
    return out;
}

// Does this MP4 sample (OBUs) start a keyframe? With repeatSeqHdr, exactly the keyframes carry a sequence header.
static inline bool sampleHasSeqHeader(const uint8_t* p, uint32_t n) {
    for (uint32_t at = 0; at < n;) {
        uint32_t total, type, plen; const uint8_t* pl;
        if (!readObu(p + at, n - at, &total, &type, &pl, &plen)) return false;
        if (type == OBU_SEQUENCE_HEADER) return true;
        at += total;
    }
    return false;
}

// What av1C needs from the sequence header (AV1 spec 5.5).
struct SeqInfo {
    uint32_t profile = 0, level = 31, tier = 0;
    uint32_t highBitdepth = 0, twelveBit = 0, mono = 0, subX = 1, subY = 1, samplePos = 0;
    uint32_t maxWidth = 0, maxHeight = 0;
};

struct BitReader {
    const uint8_t* p; uint32_t n; uint64_t pos = 0; bool bad = false;
    uint32_t f(int bits) {
        uint32_t v = 0;
        for (int i = 0; i < bits; i++) {
            if (pos >= (uint64_t)n * 8) { bad = true; return 0; }
            v = (v << 1) | ((p[pos >> 3] >> (7 - (pos & 7))) & 1);
            pos++;
        }
        return v;
    }
    uint32_t uvlc() {
        int zeros = 0;
        while (!bad && !f(1)) { if (++zeros >= 32) { bad = true; return 0; } }
        return zeros ? (f(zeros) + (1u << zeros) - 1) : 0;
    }
};

static inline bool parseSeqHeader(const SeqHeader& seq, SeqInfo& si) {
    uint32_t total, type, plen; const uint8_t* pl;
    if (!seq.len || !readObu(seq.obu, seq.len, &total, &type, &pl, &plen) || type != OBU_SEQUENCE_HEADER) return false;
    BitReader b{ pl, plen };
    si.profile = b.f(3);
    b.f(1);                                                         // still_picture
    const uint32_t reduced = b.f(1);
    uint32_t decoderModelInfo = 0, bufferDelayLen = 0;
    if (reduced) {
        si.level = b.f(5); si.tier = 0;
    } else {
        if (b.f(1)) {                                               // timing_info_present_flag
            b.f(32); b.f(32);
            if (b.f(1)) b.uvlc();                                   // equal_picture_interval
            decoderModelInfo = b.f(1);
            if (decoderModelInfo) { bufferDelayLen = b.f(5) + 1; b.f(32); b.f(5); b.f(5); }
        }
        const uint32_t initialDisplayDelay = b.f(1);
        const uint32_t ops = b.f(5) + 1;
        for (uint32_t i = 0; i < ops; i++) {
            b.f(12);                                                // operating_point_idc
            const uint32_t lvl = b.f(5);
            const uint32_t tier = lvl > 7 ? b.f(1) : 0;
            if (i == 0) { si.level = lvl; si.tier = tier; }
            if (decoderModelInfo) { if (b.f(1)) { b.f((int)bufferDelayLen); b.f((int)bufferDelayLen); b.f(1); } }
            if (initialDisplayDelay) { if (b.f(1)) b.f(4); }
        }
    }
    const int wBits = (int)b.f(4) + 1, hBits = (int)b.f(4) + 1;
    si.maxWidth = b.f(wBits) + 1;
    si.maxHeight = b.f(hBits) + 1;
    uint32_t orderHint = 0;
    if (!reduced) { if (b.f(1)) { b.f(4); b.f(3); } }               // frame_id_numbers_present_flag
    b.f(1); b.f(1); b.f(1);                                         // 128x128, filter intra, intra edge
    if (!reduced) {
        b.f(1); b.f(1); b.f(1); b.f(1);                             // interintra, masked compound, warped motion, dual filter
        orderHint = b.f(1);
        if (orderHint) { b.f(1); b.f(1); }                          // jnt_comp, ref_frame_mvs
        uint32_t forceScreen = 2;
        if (!b.f(1)) forceScreen = b.f(1);                          // seq_choose_screen_content_tools
        if (forceScreen > 0) { if (!b.f(1)) b.f(1); }               // seq_choose_integer_mv
        if (orderHint) b.f(3);
    }
    b.f(1); b.f(1); b.f(1);                                         // superres, cdef, restoration
    // color_config
    si.highBitdepth = b.f(1);
    if (si.profile == 2 && si.highBitdepth) si.twelveBit = b.f(1);
    si.mono = si.profile == 1 ? 0 : b.f(1);
    uint32_t cp = 2, tc = 2, mc = 2;
    if (b.f(1)) { cp = b.f(8); tc = b.f(8); mc = b.f(8); }
    if (si.mono) { si.subX = si.subY = 1; si.samplePos = 0; }
    else if (cp == 1 && tc == 13 && mc == 0) { si.subX = si.subY = 0; }   // sRGB 4:4:4
    else {
        b.f(1);                                                     // color_range
        if (si.profile == 0) { si.subX = si.subY = 1; }
        else if (si.profile == 1) { si.subX = si.subY = 0; }
        else if (si.twelveBit) { si.subX = b.f(1); si.subY = si.subX ? b.f(1) : 0; }
        else { si.subX = 1; si.subY = 0; }
        if (si.subX && si.subY) si.samplePos = b.f(2);
    }
    return !b.bad;
}

// The 4 fixed bytes of av1C (the sequence header OBU follows them).
static inline void av1cHeader(const SeqInfo& si, uint8_t out[4]) {
    out[0] = 0x81;                                                  // marker 1, version 1
    out[1] = (uint8_t)((si.profile << 5) | (si.level & 0x1F));
    out[2] = (uint8_t)((si.tier << 7) | (si.highBitdepth << 6) | (si.twelveBit << 5) | (si.mono << 4) |
                       (si.subX << 3) | (si.subY << 2) | (si.samplePos & 3));
    out[3] = 0;                                                     // no initial presentation delay
}

} // namespace av1

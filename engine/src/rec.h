// Papyrus - full recordings (the Record button).
//
// A recording is the same encoded stream the replay buffer gets, copied to a file as it arrives: nothing is encoded
// twice. While it runs there are two files in <clips>\Recordings:
//   <name>.recording         ftyp + mdat, growing
//   <name>.recording-index   one 8-byte entry per packet (what an MP4 needs to be playable)
// finish() turns them into <name>.mp4 by adding the MP4 index at the end. If the recorder or the PC crashes, the two
// files are still there and the next start calls the same finish(), so a recording survives a crash.
//
// Timeline: picture is constant frame rate (frame n is shown at n / fps). Each sound track is a gapless run of AAC
// frames starting `start` after the first picture. Where the sound has a hole (an app was closed) silent frames are
// written; if the picture lost time (the PC hung), sound is dropped until both agree again. So hours stay in sync.
//
// Memory is fixed: a 1 MB write buffer and one second of sound per track. No allocation per packet.
// Platform layer: Win32 or stdio (Linux tests).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "mp4.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace rec {

#ifdef _WIN32
typedef wchar_t PathChar;
#else
typedef char PathChar;
#endif

static const char kMagic[8] = { 'P', 'P', 'Y', 'R', 'E', 'C', '0', '1' };
struct Head  { char magic[8]; uint32_t width, height, fps, psBytes; };        // followed by the HevcParamSets
struct Entry { uint32_t size; uint8_t track, key; uint16_t kind; };           // kind 1: size = when the track starts (100 ns)
static_assert(sizeof(Entry) == 8, "index entries are 8 bytes on disk");

static constexpr int64_t SEC = 10000000;                                      // 100 ns units
static constexpr int64_t FRAME_T = (int64_t)Mp4Mux::AUDIO_FRAME * SEC / Mp4Mux::AUDIO_RATE;
static const uint8_t kSilence[6] = { 0x21, 0x10, 0x04, 0x60, 0x8c, 0x1c };    // one silent AAC-LC stereo frame

struct File {
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE;
    bool create(const PathChar* p) {
        h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        lowPriority();
        return h != INVALID_HANDLE_VALUE;
    }
    bool openExisting(const PathChar* p) {                                    // fails while a recorder still has it open
        h = CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        return h != INVALID_HANDLE_VALUE;
    }
    void lowPriority() {                                                      // the game's own disk reads go first
        if (h == INVALID_HANDLE_VALUE) return;
        FILE_IO_PRIORITY_HINT_INFO hint{ IoPriorityHintLow };
        SetFileInformationByHandle(h, FileIoPriorityHintInfo, &hint, sizeof hint);
    }
    bool isOpen() const { return h != INVALID_HANDLE_VALUE; }
    bool write(const void* p, size_t n) {
        const uint8_t* b = (const uint8_t*)p;
        while (n) {
            const DWORD part = n > (64u << 20) ? (64u << 20) : (DWORD)n;
            DWORD w = 0;
            if (!WriteFile(h, b, part, &w, nullptr) || w != part) return false;
            b += part; n -= part;
        }
        return true;
    }
    bool read(void* p, size_t n) { DWORD r = 0; return ReadFile(h, p, (DWORD)n, &r, nullptr) && r == n; }
    bool seek(uint64_t pos) { LARGE_INTEGER l; l.QuadPart = (LONGLONG)pos; return SetFilePointerEx(h, l, nullptr, FILE_BEGIN) != 0; }
    uint64_t size() { LARGE_INTEGER l{}; GetFileSizeEx(h, &l); return (uint64_t)l.QuadPart; }
    bool endHere() { return SetEndOfFile(h) != 0; }
    void close() { if (isOpen()) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    static void remove(const PathChar* p) { DeleteFileW(p); }
    static bool rename(const PathChar* a, const PathChar* b) { return MoveFileExW(a, b, 0) != 0; }
#else
    FILE* h = nullptr;
    bool create(const PathChar* p) { h = fopen(p, "w+b"); return h; }
    bool openExisting(const PathChar* p) { h = fopen(p, "r+b"); return h; }
    bool isOpen() const { return h; }
    bool write(const void* p, size_t n) { return fwrite(p, 1, n, h) == n; }
    bool read(void* p, size_t n) { return fread(p, 1, n, h) == n; }
    bool seek(uint64_t pos) { return fseeko(h, (off_t)pos, SEEK_SET) == 0; }
    uint64_t size() { const off_t at = ftello(h); fseeko(h, 0, SEEK_END); const off_t s = ftello(h); fseeko(h, at, SEEK_SET); return (uint64_t)s; }
    bool endHere() { fflush(h); return true; }
    void close() { if (h) fclose(h); h = nullptr; }
    static void remove(const PathChar* p) { ::remove(p); }
    static bool rename(const PathChar* a, const PathChar* b) { return ::rename(a, b) == 0; }
#endif
};

static constexpr uint64_t DATA_START = (uint64_t)Mp4Mux::FTYP_LEN + Mp4Mux::MDAT_HDR_LEN;

struct Writer {
    enum { OUT_BYTES = 1 << 20, IDX_MAX = 4096, GROUP_BYTES = 128 << 10, GROUP_MAX = 128, AUDIO_MAX = 8192 };

    File     data, idx;
    uint8_t* out = nullptr;   size_t outN = 0;
    Entry*   ent = nullptr;   size_t entN = 0;
    uint8_t* groups = nullptr;
    struct Track {
        bool     started = false;
        int64_t  start = 0;               // first sample, after the first picture
        uint64_t n = 0;                   // AAC frames written so far
        int64_t  lastT = 0;
        int      off = 0;                 // packets in a row that did not sit where they belong
        bool     dropping = false;
        size_t   bytes = 0;  int count = 0;
        uint32_t sizes[GROUP_MAX];
    } tr[Mp4Mux::MAX_TRACKS];
    uint32_t fps = 0;
    uint64_t flushedAt = 0;
    uint64_t frames = 0, bytes = 0;       // pictures, bytes of sample data
    uint64_t silentFrames = 0, droppedSound = 0;
    int64_t  t0 = 0, base = 0, minNow = 0, minPrev = 0;
    bool     failed = false;

    bool open(const PathChar* dataPath, const PathChar* idxPath, uint32_t w, uint32_t h, uint32_t framesPerSecond, const HevcParamSets& ps) {
        if (!out) {
            out = (uint8_t*)malloc(OUT_BYTES);
            ent = (Entry*)malloc(sizeof(Entry) * (IDX_MAX + 16));
            groups = (uint8_t*)malloc((size_t)GROUP_BYTES * Mp4Mux::MAX_TRACKS);
        }
        if (!out || !ent || !groups) return false;
        outN = entN = 0; flushedAt = 0; frames = bytes = silentFrames = droppedSound = 0; failed = false;
        t0 = base = minNow = minPrev = 0;
        for (Track& k : tr) k = Track{};
        fps = framesPerSecond;
        if (!data.create(dataPath)) return false;
        if (!idx.create(idxPath)) { data.close(); File::remove(dataPath); return false; }
        uint8_t hdr[64];
        uint32_t n = Mp4Mux::writeFtyp(hdr, ps.av1);
        n += Mp4Mux::writeMdatHeader(hdr + n, 0);
        Head head{};
        memcpy(head.magic, kMagic, 8);
        head.width = w; head.height = h; head.fps = fps; head.psBytes = (uint32_t)sizeof ps;
        if (data.write(hdr, n) && idx.write(&head, sizeof head) && idx.write(&ps, sizeof ps)) return true;
        close();
        File::remove(dataPath); File::remove(idxPath);
        return false;
    }

    // --- picture: begin, any number of put(), end ------------------------------------------------------------------
    void beginVideo(bool key, int64_t t) {
        if (key) {
            flushSound();                                            // each second of sound sits together, track by track
            if (frames - flushedAt >= 2 * (uint64_t)fps) { flushOut(); flushIdx(); flushedAt = frames; }   // a crash costs about 2 s at most
        }
        if (!frames) { t0 = t; base = minNow = minPrev = 0; }
        // How late the picture's own clock runs. One late frame means nothing; if even the most punctual frame of
        // the last seconds is late, time was lost for good and the timeline moves.
        const int64_t dev = (t - t0) - (int64_t)(frames * (uint64_t)SEC / fps);
        if (frames % fps == 0) { minPrev = frames ? minNow : dev; minNow = dev; }
        if (dev < minNow) minNow = dev;
        base = minNow < minPrev ? minNow : minPrev;
        frames++;
    }
    void put(const uint8_t* p, size_t n) {
        bytes += n;
        while (n) {
            if (outN == OUT_BYTES) flushOut();
            size_t part = OUT_BYTES - outN;
            if (part > n) part = n;
            memcpy(out + outN, p, part);
            outN += part; p += part; n -= part;
        }
    }
    void endVideo(bool key, uint32_t size) { entry(size, 0, key ? 1 : 0, 0); }

    // --- sound: returns where to copy the packet, or null if it does not belong in the file ---------------------------
    uint8_t* audioSlot(int track, int64_t t, uint32_t size) {
        if (!frames || track < 1 || track >= Mp4Mux::MAX_TRACKS || !size || size > AUDIO_MAX) return nullptr;
        Track& k = tr[track];
        const int64_t pos = t - t0 - base;
        if (!k.started) {
            if (pos < 0) return nullptr;                             // before the first picture
            k.started = true;
            const int64_t whole = pos / FRAME_T;
            k.start = pos - whole * FRAME_T;
            entry((uint32_t)k.start, track, 0, 1);
            for (int64_t i = 0; i < whole; i++) silent(track);       // the app started later than the recording
        } else {
            const int64_t diff = pos - (k.start + (int64_t)k.n * FRAME_T);
            const bool hole = t - k.lastT > FRAME_T + SEC / 16;      // this track itself stopped for a while
            k.off = (diff > SEC / 16 || diff < -SEC / 16) ? k.off + 1 : 0;
            if ((hole && diff > SEC / 16) || (k.off > 150 && diff > 0)) {
                for (int64_t i = (diff + FRAME_T / 2) / FRAME_T; i > 0; i--) silent(track);
                k.off = 0;
            } else if (k.off > 150) { k.dropping = true; k.off = 0; }
            if (k.dropping) {
                if (diff < -FRAME_T / 2) { k.lastT = t; droppedSound++; return nullptr; }
                k.dropping = false;
            }
        }
        k.lastT = t;
        return slot(track, size);
    }

    // Everything received so far, to the disk. The index is always written after the data it describes.
    bool flush() { flushSound(); flushOut(); flushIdx(); return !failed; }
    void close() { data.close(); idx.close(); }

private:
    uint8_t* slot(int track, uint32_t size) {
        Track& k = tr[track];
        if (k.count == GROUP_MAX || k.bytes + size > GROUP_BYTES) flushSound(track);
        uint8_t* p = groups + (size_t)track * GROUP_BYTES + k.bytes;
        k.sizes[k.count++] = size;
        k.bytes += size;
        k.n++;
        return p;
    }
    void silent(int track) { memcpy(slot(track, sizeof kSilence), kSilence, sizeof kSilence); silentFrames++; }
    void flushSound(int track) {
        Track& k = tr[track];
        if (!k.count) return;
        put(groups + (size_t)track * GROUP_BYTES, k.bytes);
        const int n = k.count;
        k.count = 0; k.bytes = 0;
        for (int i = 0; i < n; i++) entry(k.sizes[i], track, 0, 0);
    }
    void flushSound() { for (int t = 1; t < Mp4Mux::MAX_TRACKS; t++) flushSound(t); }
    // Always called when `out` ends exactly at this entry's data or later, so flushing here keeps the order right.
    void entry(uint32_t size, int track, int key, int kind) {
        ent[entN++] = Entry{ size, (uint8_t)track, (uint8_t)key, (uint16_t)kind };
        if (entN >= IDX_MAX || outN >= OUT_BYTES / 2) { flushOut(); flushIdx(); }
    }
    void flushOut() { if (outN && !failed && !data.write(out, outN)) failed = true; outN = 0; }
    void flushIdx() { if (entN && !failed && !idx.write(ent, entN * sizeof(Entry))) failed = true; entN = 0; }
};

struct Result { double seconds = 0; uint64_t bytes = 0; uint32_t height = 0, fps = 0; };

// Makes the finished MP4 from the two working files and removes them. Also used for recordings a crash left behind:
// entries whose data never reached the disk are left out. names[t] = the name of track t.
static inline bool finish(const PathChar* dataPath, const PathChar* idxPath, const PathChar* finalPath, const char* const* names,
                          Result& res, std::string& err) {
    File d, x;
    if (!d.openExisting(dataPath)) { err = "the recording is in use or missing"; return false; }
    if (!x.openExisting(idxPath)) { d.close(); err = "the recording's index is missing"; return false; }
    Head head{};
    HevcParamSets ps;
    bool ok = x.read(&head, sizeof head) && !memcmp(head.magic, kMagic, 8) && head.psBytes == sizeof ps && x.read(&ps, sizeof ps) &&
              head.fps && ps.complete();
    const uint64_t first = sizeof head + sizeof ps;
    const uint64_t count = ok && x.size() > first ? (x.size() - first) / sizeof(Entry) : 0;
    const uint64_t have = d.size() > DATA_START ? d.size() - DATA_START : 0;
    enum { CHUNK = 8192 };
    Entry* e = (Entry*)malloc(CHUNK * sizeof(Entry));
    ok = ok && e && count;
    if (!ok) err = "the recording's index is damaged";

    // Pass 1 counts, pass 2 fills the MP4 index.
    Mp4Mux m;
    uint64_t use = 0, total = 0, n[Mp4Mux::MAX_TRACKS] = {}, maxAudio = 1;
    for (int pass = 0; ok && pass < 2; pass++) {
        if (pass) {
            for (int t = 1; t < Mp4Mux::MAX_TRACKS; t++) if (n[t] > maxAudio) maxAudio = n[t];
            if (!n[0]) { ok = false; err = "nothing was recorded"; break; }
            if (!m.init(n[0], maxAudio, head.width, head.height, head.fps)) { ok = false; err = "not enough memory for the index"; break; }
        }
        ok = x.seek(first);
        uint64_t rel = 0;
        for (uint64_t at = 0, end = pass ? use : count; ok && at < end;) {
            const size_t c = (size_t)(end - at < CHUNK ? end - at : CHUNK);
            if (!x.read(e, c * sizeof(Entry))) { ok = false; err = "could not read the recording's index"; break; }
            bool stop = false;
            for (size_t i = 0; i < c; i++) {
                const Entry& k = e[i];
                if (k.track >= Mp4Mux::MAX_TRACKS || k.kind > 1 || (!k.kind && (!k.size || rel + k.size > have))) { stop = true; break; }
                if (k.kind) { if (pass) m.tr[k.track].emptyMs = (k.size + 5000) / 10000; }
                else {
                    if (pass) m.add(k.track, k.size, k.key != 0, rel); else n[k.track]++;
                    rel += k.size;
                }
                if (!pass) { use = at + i + 1; total = rel; }
            }
            if (stop) break;
            at += c;
        }
    }
    free(e);
    x.close();
    if (ok) {
        for (int t = 1; t < Mp4Mux::MAX_TRACKS; t++) m.setName(t, names[t]);
        const uint32_t len = m.buildMoov(ps, DATA_START);
        uint8_t mh[Mp4Mux::MDAT_HDR_LEN];
        Mp4Mux::writeMdatHeader(mh, total);
        ok = len && d.seek(DATA_START + total) && d.write(m.moov, len) && d.endHere() && d.seek(Mp4Mux::FTYP_LEN) && d.write(mh, sizeof mh);
        if (!ok) err = "could not write the end of the file (disk full?)";
        res.seconds = (double)n[0] / head.fps;
        res.bytes = DATA_START + total + len;
        res.height = head.height; res.fps = head.fps;
        for (Mp4Mux::Track& k : m.tr) { free(k.sizes); free(k.offs); free(k.sync); free(k.durs); }
        free(m.moov);
    }
    d.close();
    if (!ok) return false;
    if (!File::rename(dataPath, finalPath)) { err = "could not give the recording its name"; return false; }
    File::remove(idxPath);
    return true;
}

} // namespace rec

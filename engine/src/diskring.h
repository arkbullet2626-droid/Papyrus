// Papyrus - SSD replay buffer.
// The replay ring's bytes go to one pre-sized file instead of a RAM slab. RAM holds only a small staging ring
// (the last few seconds) that a writer thread flushes to the file in 1 MB blocks, written in place round and round
// (no file creation or deletion while recording). The file is opened "delete on close", so it disappears when
// the recorder stops, and even if it crashes.
//
// Logical byte offsets are the ring's own (monotonic). Byte L lives at file position L % cap once flushed,
// and at stage position L % stageCap until the stage wraps over it.
//   written  - bytes appended so far (== ring.byteHead)
//   flushed  - bytes written to the file (always a multiple of BLOCK)
//   flushing - end of the block being written right now (>= flushed)
// A file read of [off, off+n) is good if, after reading, no block at or beyond off + cap has been started:
// flushing <= off + cap.
//
// Platform layer: Win32 (unbuffered, so gigabytes of buffer never fill the Windows file cache) or POSIX
// (used by the Linux tests).
#pragma once
#include "ring.h"
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <cstdlib>
#endif

struct DiskStore final : RingStore {
    static constexpr uint64_t BLOCK = 1ull << 20;          // write unit
    static constexpr uint64_t ALIGN = 4096;                // unbuffered I/O alignment

    uint64_t cap = 0;                                      // file size == ring capacity (multiple of BLOCK)
    uint8_t* stage = nullptr;
    uint64_t stageCap = 0;                                 // multiple of BLOCK
    uint8_t* readBuf = nullptr;                            // aligned bounce buffer for file reads (BLOCK + 2 * ALIGN)
    std::atomic<uint64_t> written{ 0 }, flushed{ 0 }, flushing{ 0 };
    std::atomic<uint64_t> badEnd{ 0 };                     // bytes before this may be wrong (the disk fell behind)
    std::atomic<uint64_t> stalls{ 0 };                     // times put() had to wait for the disk
    std::atomic<bool> quit{ false }, ioFailed{ false };

#ifdef _WIN32
    HANDLE wf = INVALID_HANDLE_VALUE, rf = INVALID_HANDLE_VALUE;
    HANDLE evData = nullptr, evSpace = nullptr, thread = nullptr;
#else
    int wfd = -1, rfd = -1;
    pthread_t thread{};
    bool threadOn = false;
#endif

    // ---- platform layer -----------------------------------------------------------------------------------------
#ifdef _WIN32
    static uint8_t* allocAligned(uint64_t n) { return (uint8_t*)VirtualAlloc(nullptr, (SIZE_T)n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); }
    static void freeAligned(uint8_t* p) { if (p) VirtualFree(p, 0, MEM_RELEASE); }
    bool writeAt(uint64_t pos, const uint8_t* p, uint64_t n) {
        OVERLAPPED o{};
        o.Offset = (DWORD)pos; o.OffsetHigh = (DWORD)(pos >> 32);
        DWORD w = 0;
        return WriteFile(wf, p, (DWORD)n, &w, &o) && w == n;
    }
    bool readAt(uint64_t pos, uint8_t* p, uint64_t n) {
        OVERLAPPED o{};
        o.Offset = (DWORD)pos; o.OffsetHigh = (DWORD)(pos >> 32);
        DWORD r = 0;
        return ReadFile(rf, p, (DWORD)n, &r, &o) && r == n;
    }
    void signalData() { SetEvent(evData); }
    void waitData(unsigned ms) { WaitForSingleObject(evData, ms); }
    void signalSpace() { SetEvent(evSpace); }
    bool waitSpace(unsigned ms) { return WaitForSingleObject(evSpace, ms) == WAIT_OBJECT_0; }
    static DWORD WINAPI threadMain(void* self) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ((DiskStore*)self)->writerLoop();
        return 0;
    }
#else
    static uint8_t* allocAligned(uint64_t n) { void* p = nullptr; return posix_memalign(&p, ALIGN, (size_t)n) == 0 ? (uint8_t*)p : nullptr; }
    static void freeAligned(uint8_t* p) { free(p); }
    bool writeAt(uint64_t pos, const uint8_t* p, uint64_t n) { return pwrite(wfd, p, (size_t)n, (off_t)pos) == (ssize_t)n; }
    bool readAt(uint64_t pos, uint8_t* p, uint64_t n) { return pread(rfd, p, (size_t)n, (off_t)pos) == (ssize_t)n; }
    void signalData() {}
    void waitData(unsigned ms) { timespec t{ 0, (long)ms * 1000000L }; nanosleep(&t, nullptr); }
    void signalSpace() {}
    bool waitSpace(unsigned ms) { timespec t{ 0, 1000000L }; for (unsigned i = 0; i < ms; i++) { nanosleep(&t, nullptr); if (written.load() - flushed.load() < stageCap) return true; } return false; }
    static void* threadMain(void* self) { ((DiskStore*)self)->writerLoop(); return nullptr; }
#endif

    // ---- set-up -------------------------------------------------------------------------------------------------
    // capBytes and stageBytes are rounded up to whole blocks. err gets a short reason on failure.
    bool open(const
#ifdef _WIN32
              wchar_t*
#else
              char*
#endif
              path, uint64_t capBytes, uint64_t stageBytes, char* err, size_t errCap) {
        cap = (capBytes + BLOCK - 1) / BLOCK * BLOCK;
        stageCap = (stageBytes + BLOCK - 1) / BLOCK * BLOCK;
        if (stageCap < 4 * BLOCK) stageCap = 4 * BLOCK;
        if (cap < stageCap) cap = stageCap;
        stage = allocAligned(stageCap);
        readBuf = allocAligned(BLOCK + 2 * ALIGN);
        if (!stage || !readBuf) { snprintf(err, errCap, "out of memory for the staging buffer"); return false; }
#ifdef _WIN32
        wf = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING, nullptr);
        if (wf == INVALID_HANDLE_VALUE) { snprintf(err, errCap, "could not create the buffer file (Windows error %lu)", GetLastError()); return false; }
        FILE_ALLOCATION_INFO alloc{};
        alloc.AllocationSize.QuadPart = (LONGLONG)cap;                 // reserve the space now: fails early if the disk is too full
        if (!SetFileInformationByHandle(wf, FileAllocationInfo, &alloc, sizeof alloc)) {
            snprintf(err, errCap, "not enough free space for the %llu MB buffer file (Windows error %lu)", (unsigned long long)(cap >> 20), GetLastError());
            return false;
        }
        FILE_IO_PRIORITY_HINT_INFO hint{ IoPriorityHintLow };          // the game's own disk reads go first
        SetFileInformationByHandle(wf, FileIoPriorityHintInfo, &hint, sizeof hint);
        rf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_NO_BUFFERING, nullptr);
        if (rf == INVALID_HANDLE_VALUE) { snprintf(err, errCap, "could not open the buffer file for reading (Windows error %lu)", GetLastError()); return false; }
        evData = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        evSpace = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        thread = CreateThread(nullptr, 0, threadMain, this, 0, nullptr);
        if (!thread) { snprintf(err, errCap, "could not start the disk writer"); return false; }
#else
        wfd = ::open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
        rfd = ::open(path, O_RDONLY);
        if (wfd < 0 || rfd < 0) { snprintf(err, errCap, "could not create the buffer file"); return false; }
        unlink(path);
        if (pthread_create(&thread, nullptr, threadMain, this) != 0) { snprintf(err, errCap, "could not start the disk writer"); return false; }
        threadOn = true;
#endif
        return true;
    }

    void close() {
        quit.store(true);
#ifdef _WIN32
        if (thread) { SetEvent(evData); WaitForSingleObject(thread, 5000); CloseHandle(thread); thread = nullptr; }
        if (rf != INVALID_HANDLE_VALUE) { CloseHandle(rf); rf = INVALID_HANDLE_VALUE; }
        if (wf != INVALID_HANDLE_VALUE) { CloseHandle(wf); wf = INVALID_HANDLE_VALUE; }   // deletes the file
        if (evData) { CloseHandle(evData); evData = nullptr; }
        if (evSpace) { CloseHandle(evSpace); evSpace = nullptr; }
#else
        if (threadOn) { pthread_join(thread, nullptr); threadOn = false; }
        if (rfd >= 0) { ::close(rfd); rfd = -1; }
        if (wfd >= 0) { ::close(wfd); wfd = -1; }
#endif
        freeAligned(stage); stage = nullptr;
        freeAligned(readBuf); readBuf = nullptr;
    }

    // ---- writer thread --------------------------------------------------------------------------------------------
    void writerLoop() {
        while (!quit.load()) {
            waitData(50);
            for (;;) {
                const uint64_t f = flushed.load();
                if (written.load() - f < BLOCK) break;
                flushing.store(f + BLOCK);                 // readers of the file area this overwrites now know
                if (!writeAt(f % cap, stage + f % stageCap, BLOCK)) ioFailed.store(true);
                flushed.store(f + BLOCK);
                signalSpace();
                if (quit.load()) return;
            }
        }
    }

    // ---- RingStore (called with the ring's lock held) -------------------------------------------------------------
    void put(uint64_t off, const uint8_t* p, uint32_t n) override {
        // The stage must not overwrite bytes the writer has not saved yet. Normally there are seconds of room;
        // if the disk stalls, wait up to 2 s, then give up on these bytes (clips that include them are refused).
        bool lost = false;
        while (off + n - flushed.load() > stageCap) {
            stalls++;
            signalData();
            if (!waitSpace(2000) && off + n - flushed.load() > stageCap) { lost = true; break; }
        }
        if (!lost) {
            const uint64_t o = off % stageCap;
            const uint64_t first = (n < stageCap - o) ? n : stageCap - o;
            memcpy(stage + o, p, (size_t)first);
            if (first < n) memcpy(stage, p + first, (size_t)(n - first));
        } else {
            badEnd.store(off + n);
        }
        written.store(off + n);
        if (written.load() - flushed.load() >= BLOCK) signalData();
    }

    // From the staging memory, if it is still there.
    bool get(uint64_t off, uint8_t* dst, uint32_t n) const override {
        const uint64_t w = written.load();
        if (off + n > w || off + stageCap < w) return false;      // not appended yet, or already overwritten in the stage
        const uint64_t o = off % stageCap;
        const uint64_t first = (n < stageCap - o) ? n : stageCap - o;
        memcpy(dst, stage + o, (size_t)first);
        if (first < n) memcpy(dst + first, stage, (size_t)(n - first));
        return true;
    }

    // ---- file reads (no lock needed) ---------------------------------------------------------------------------------
    // Reads [off, off+n) (n <= BLOCK) from the file. Returns false if it was overwritten before or while reading.
    bool readFile(uint64_t off, uint8_t* dst, uint32_t n) {
        if (n > BLOCK || off + n > flushed.load()) return false;
        uint32_t done = 0;
        while (done < n) {
            const uint64_t pos = (off + done) % cap;
            const uint64_t piece = (n - done < cap - pos) ? n - done : cap - pos;   // stop at the end of the file
            const uint64_t a0 = pos / ALIGN * ALIGN;
            const uint64_t a1 = (pos + piece + ALIGN - 1) / ALIGN * ALIGN;
            if (!readAt(a0, readBuf, a1 - a0)) return false;
            memcpy(dst + done, readBuf + (pos - a0), (size_t)piece);
            done += (uint32_t)piece;
        }
        return flushing.load() <= off + cap;                       // nothing newer landed on top of it meanwhile
    }

    bool damaged(uint64_t from) const { return from < badEnd.load(); }
};

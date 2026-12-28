#!/usr/bin/env python3
"""Exercise the replayed framebuffer's timer and CPU fallback control flow.

This is a host regression test with IOKit/rendering stubs, not a kernel build or
hardware test. --through 297 runs the fallback cases against the old source.
"""
import argparse
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import re
import runpy
import subprocess
import tempfile


HARNESS = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
static uint64_t clock_now;
constexpr uint64_t NSEC_PER_USEC = 1000;
static uint64_t mach_absolute_time() { return clock_now; }
[[maybe_unused]] static void nanoseconds_to_absolutetime(uint64_t n, uint64_t *a) { *a = n; }
struct IOTimerEventSource {
    uint64_t deadline = 0;
    void wakeAtTime(uint64_t t) { deadline = t; }
    void setTimeoutUS(uint32_t us) { deadline = clock_now + us * NSEC_PER_USEC; }
};
static void check(bool ok, const char *message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
struct Memory { uint64_t getLength() { return 16; } };
struct SweetSurface {
    uint32_t width = 2, height = 2, pixelFormat = 0x42475241;
    uint32_t bytesPerRow = 8, bytesPerElement = 4, elementWidth = 1, elementHeight = 1;
    uint32_t offset = 0, wrapDelta = 0, poolPages = 0, gpuBlits = 0, gpuBlitsSeen = 0;
    bool pooled = false;
    Memory backing;
    Memory *memory = &backing;
    uint32_t pixels[4] = {1, 2, 3, 4};
    uintptr_t kernelAddress() { return reinterpret_cast<uintptr_t>(pixels); }
    void release() {}
};
static SweetSurface surfaces[2];
static SweetSurface *sweet_surface_copy(uint32_t id) {
    return id >= 1 && id <= 2 ? &surfaces[id - 1] : nullptr;
}
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
static bool sweet_lowpool_cacheable() { return false; }
static void sweet_dma_sync_va(const void *, size_t) {}
static unsigned panel_calls;
static int panel_error;
static int display_status = 1;
[[maybe_unused]] static bool sweet_board_raphael() { return true; }
[[maybe_unused]] static int sweet_gpu_display_status(uint32_t fence, uint32_t epoch) {
    check(!fence && epoch == 7, "CPU read must check the latest draw against this frame's epoch");
    return display_status;
}
static int sweet_scanout_panel() { ++panel_calls; return panel_error; }
static uint32_t sweet_scanout_flush_bits() { return 0x20001; }
static void IOLog(const char *, ...) {}
static unsigned sweet_fb_swaps_logged = 16;
static int sweet_fb_hud;
constexpr uint32_t SWEET_FB_LAYERS = 4, SWEET_FB_FORMAT_BGRA = 0x42475241;
constexpr uint64_t PAGE_SIZE = 4096;
static uint32_t get32(const uint8_t *p, size_t n) {
    uint32_t v; std::memcpy(&v, p + n, 4); return v;
}
static void put32(uint8_t *p, size_t n, uint32_t v) { std::memcpy(p + n, &v, 4); }
class AppleCLCD {
public:
    uint32_t fCurSwapID = 0, fFront = 0, fDrawIdx = 0, fBarsMask = 0;
    uint32_t fHwStride = 8, fLogicalH = 2, fRowBytes = 8, fHeight = 2, fWidth = 2;
    uint32_t fLastFlush = 0, fSwapScanID = 0, fSwapPrevScan = 0;
    uint64_t fScanoutQueuedAt = 0;
    int fScale = 2, fOffX = 0, fOffY = 0;
    bool fZc = true, fEmptyBlackArmed = true, fFlip = false, fHw = false;
    bool fScanout = true, fScanoutOn = true, fZcFront = true, fHudReady = false;
    bool fScanCopy = false, fScanBlitExpired = false;
    int fScanBlitT = -1;
    uint32_t fCurEpoch = 7;
    bool scaled_ok = true, scanned = false;
    uint32_t storage[4] = {9, 9, 9, 9};
    uintptr_t fPixels = reinterpret_cast<uintptr_t>(storage), fDraw = 0, fBufVA[3] = {};
    SweetSurface *fSurface = nullptr;
    uint64_t fLatchSeenAbs = 7, fCopyFrames = 0, fZcFrames = 0;
    uint64_t fHudDrawAbs = 0, fHudCopyMaxAbs = 0;
    struct Stats {
        uint64_t emptySwaps = 0, emptyKept = 0, latchWaitAbs = 0, cleanAbs = 0;
        uint64_t cleans = 0, copy = 0, copyAbs = 0, copyMaxAbs = 0, gpuDrops = 0;
    } fSt;
    void quietConsole() {}
    bool zcPresent(const uint8_t *, uint32_t) { return scanned; }
    void waitLatch() {}
    void presentCanvas(SweetSurface *, uintptr_t, int, int, int, int, int, int) {}
    bool presentScaled(SweetSurface *, uintptr_t, int, int, int, int, int, int,
                       bool, bool &full) { full = scaled_ok; return scaled_ok; }
    bool hudUsable() { return false; }
    void hudBlit(uintptr_t, uint32_t) {}
    void scanTo(uint32_t) {}
    void zcStats(const char *) {}
    void present(const uint8_t *rec);
};
// IMPLEMENTATION
// VSYNC_FIXTURE
static void fallback_tests() {
    uint8_t rec[0x200] = {};
    put32(rec, 0x50, 23);
    put32(rec, 0x54, 1);
    put32(rec, 0x104, 1);
    put32(rec, 0xcc, 2); put32(rec, 0xd0, 2);
#ifdef CHECK_DISPLAY_EPOCH
    for (int status = -1; status <= 0; ++status) {
        AppleCLCD fb; panel_calls = 0; fb.fScale = 0; display_status = status;
        fb.present(rec);
        check(!panel_calls && !fb.fCopyFrames && fb.fSt.gpuDrops == 1 && fb.storage[0] == 9,
              "refused scanout must never copy a reset or pending draw on the CPU");
    }
    display_status = 1;
    std::puts("PASS: CPU fallback keeps the previous frame on late draws and lost epochs");
#endif
    {
        AppleCLCD fb; panel_calls = 0; panel_error = 0;
        fb.fSwapScanID = 22; clock_now = 500;
        fb.present(rec);
        check(panel_calls == 1 && !fb.fZcFront && fb.fSwapScanID == 23,
              "single unblended scaled fallback must switch to the copied buffer");
#ifdef CHECK_SCAN_PENDING
        check(fb.fSwapPrevScan == 22 && fb.fScanoutQueuedAt == 500 && !fb.fLatchSeenAbs,
              "panel fallback starts a fresh latch interval and retains its predecessor");
#endif
    }
    {
        AppleCLCD fb; panel_calls = 0; panel_error = 16;
        fb.present(rec);
        check(panel_calls == 1 && fb.fZcFront && fb.fSwapScanID == 0 && fb.fLatchSeenAbs == 7,
              "refused pipe transition must retain the old front state");
        panel_error = 0;
    }
    {
        AppleCLCD fb; panel_calls = 0; fb.scaled_ok = false;
        fb.present(rec);
        check(panel_calls == 0 && fb.fZcFront,
              "invalid layer must not expose an unchanged CPU buffer");
    }
    {
        AppleCLCD fb; panel_calls = 0; fb.scanned = true;
        fb.present(rec);
        check(panel_calls == 0 && fb.fZcFront && !fb.fEmptyBlackArmed,
              "successful direct scanout must remain active");
    }
    {
        AppleCLCD fb; panel_calls = 0; fb.fScale = 0;
        fb.present(rec);
        check(panel_calls == 1 && !fb.fZcFront && fb.storage[0] == 1,
              "raw CPU fallback must also switch to the copied buffer");
    }
    {
        put32(rec, 0x58, 2); put32(rec, 0x104, 3);
        AppleCLCD fb; panel_calls = 0;
        fb.present(rec);
        check(panel_calls == 1 && !fb.fZcFront,
              "multiple scaled layers must still return to the CPU canvas");
    }
    {
        std::memset(rec, 0, sizeof(rec));
        AppleCLCD fb; panel_calls = 0;
        fb.present(rec);
        check(panel_calls == 1 && !fb.fZcFront && fb.storage[0] == 0,
              "first empty clear must become visible");
        panel_calls = 0; fb.fZcFront = true;
        fb.present(rec);
        check(panel_calls == 0 && fb.fZcFront && fb.fSt.emptyKept == 1,
              "subsequent empty swaps must retain the current frame");
    }
    std::puts("PASS: seven CPU fallback scenarios and empty-swap retention");
}
// TIMER_TESTS
int main() {
    fallback_tests();
    // RUN_VSYNC
    // RUN_TIMER
}
'''

VSYNC_FIXTURE = r'''
constexpr unsigned SWEET_FB_SWAP_REC_SIZE = 0x46c;
#ifdef CHECK_SCAN_PENDING
// CTL_DEFINES
constexpr uint32_t SWEET_FB_VSYNC_US = 16667;
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void IOLockLock(int) {}
static unsigned released;
static void sweet_hold_release(SweetSurface **held) {
    for (unsigned i = 0; i < 4; ++i) if (held[i]) ++released;
}
#endif
#ifdef CHECK_CANCELLED
using IOReturn = int;
constexpr int kIOReturnSuccess = 0, kIOReturnBusy = -1;
static void delay_for_interval(unsigned count, uint64_t scale) { clock_now += count * scale; }
#endif
#ifdef CHECK_SYNC_SCANOUT
constexpr uint64_t NSEC_PER_MSEC = 1000000;
static uint32_t gpu_epoch = 7, hints, unpins, *bounce_flush;
static uint32_t sweet_gpu_display_epoch() { return gpu_epoch; }
static void sweet_gpu_display_wait(uint32_t fence) { check(fence != 0, "hint needs a fence"); ++hints; }
static void IODelay(unsigned us) {
    check(us == 20, "only the existing latch confirmation may spin");
    clock_now += us * NSEC_PER_USEC;
    if (bounce_flush) { *bounce_flush = 1; bounce_flush = nullptr; }
}
struct sweet_fb_trace_rec { uint64_t done, latch; };
static sweet_fb_trace_rec *sweet_fb_trace_of(uint32_t) { return nullptr; }
static void sweet_hold(SweetSurface *s, bool on) {
    check(s && !on, "zcPoll only unpins prior surface references"); ++unpins;
}
#endif
#ifdef CHECK_PACING
constexpr uint64_t NSEC_PER_SEC = 1000000000;
constexpr unsigned SWEET_FB_NOTIFY_VSYNC = 1, SWEET_FB_BL_STEPS = 12;
static uint64_t sweet_abs_us(uint64_t time) { return time / NSEC_PER_USEC; }
struct IOMobileFramebufferUserClient {
    uint64_t stamp = 0;
    unsigned getCount() const { return 1; }
    auto *getObject(unsigned) { return this; }
    void notify(unsigned type, const uint64_t *values, unsigned count) {
        check(type == SWEET_FB_NOTIFY_VSYNC && count == 6, "expected vsync notification");
        stamp = values[2] | (values[3] << 32);
    }
};
#endif
struct Queue {
    unsigned fFlushTicks = 2, fence = 0, releases = 0, displayed = 0, calls = 0;
    uint32_t fPendEpoch = 8, fCurEpoch = 0;
    bool fDirty = true;
#ifdef CHECK_SCAN_PENDING
    uint32_t fLastFlush = 0x20001, fVsyncUS = 16667;
    uint32_t regs[(SWEET_MDP_CTL0 + SWEET_MDP_CTL_FLUSH) / 4 + 1] = {};
    uint32_t &flush = regs[(SWEET_MDP_CTL0 + SWEET_MDP_CTL_FLUSH) / 4];
    uintptr_t fMdp = reinterpret_cast<uintptr_t>(regs);
    uint64_t fScanoutQueuedAt = 0;
    bool fEarly = true, fScanoutOn = true, fWatching = false;
    bool scanoutBusy();
    bool fPowerOff = false, fScanBlitSource = false, fScanBlitExpired = false;
    bool fLatePresent = false, fShowValid = false, fEmptyBlackArmed = true;
    uint64_t fPendAbs = clock_now;
    uint32_t fShowEpoch = 0;
    uint8_t fEarlyRec[SWEET_FB_SWAP_REC_SIZE] = {}, fShowRec[SWEET_FB_SWAP_REC_SIZE] = {};
    SweetSurface *fShowHold[4] = {};
    struct {
        unsigned coalesced = 0, swapCancelled = 0, swapWaits = 0, swapWaitTimeouts = 0;
        unsigned gpuHolds = 0, gpuHoldTimeouts = 0, gpuDrops = 0, gpuLateHolds = 0, gpuSlowReady = 0;
        unsigned scLatched = 0, scGuardTimeouts = 0, scanRetries = 0, ticks = 0;
        uint64_t swapWaitAbs = 0;
    } fSt;
#ifdef CHECK_CANCELLED
    bool fSwapSync = false, fScanout = true, fVsyncAlign = false;
    uint32_t fCancelID = 0, fCancelEpoch = 0, fCancelledThrough = 0;
    uint32_t fSwapDone = 8, fSwapScanID = 8, fSwapPrevScan = 7, fSwapDepth = 1, fSwapNewest = 9;
    void retireUnscanned(uint32_t, uint32_t);
    bool swapReady(uint32_t);
    void notePhase(uint64_t) {}
    IOReturn swapWaitInner(uint32_t);
#endif
    IOTimerEventSource timer, *fSwapTimer = &timer;
#ifdef CHECK_SYNC_SCANOUT
    uint64_t fGuardAbs = 0, fLatchSeenAbs = 0;
    uint32_t fPendFence = 12, fZcCount = 0;
    SweetSurface *fZcHeld[4] = {};
    bool fPendHinted = false, fLatchConfirm = false, fZcFront = false, clearOnWatch = false;
    bool sweet_gpu_fence_passed(uint32_t id) { ++calls; return !id || !fence; }
    bool syncScanout() const;
    bool latchedNow();
    void zcPoll(bool force = false);
#else
    void zcPoll() {}
#endif
    void scanBlitPoll() {}
    void latchWatch() {
#ifdef CHECK_SYNC_SCANOUT
        if (clearOnWatch) flush = 0;
#endif
        fWatching = (flush & fLastFlush) != 0;
        if (fWatching) fSwapTimer->setTimeoutUS(150);
    }
    bool scanGpuActive() { return false; }
    void quietConsole() {}
#ifdef CHECK_PACING
    bool fPaceSync = true, fOfficialLatch = true, fVsyncSmooth = false, fLatchCoarseWake = false;
    bool fScanGpuBusy = false, fPendRetried = false, fZc = false;
    bool refuse = false, transient = false, replace = false, queueScan = false;
    uint64_t fVsyncCount = 0, fLastStamp = 0, fNextVsyncAbs = 0, fOfficialLatchAnchor = 0;
    uint64_t fPhaseAbs = 0, fPeriodAbs = 0;
    IOTimerEventSource vsyncTimer;
    IOMobileFramebufferUserClient client, *fClients = &client;
    bool fBlOK = false, fBlOffFailed = false, fBlackDone = true;
    unsigned fBlPos = 0, fBlReq = 0, fBlReqApplied = 0, fBlRaw[2] = {};
    bool blSet(bool) { return true; }
    void blackout() {}
    void statsTick(uint64_t) {}
    void hudTick(uint64_t) {}
    bool pacedScanout() const;
    static void vsyncFired(void *, IOTimerEventSource *);
#endif
    bool zcPresent(uint8_t *rec, uint32_t) {
#ifdef CHECK_PACING
        if (refuse) {
            if (transient) fScanGpuBusy = true;
            if (replace) {
                fPending[0] = 13; fDirty = true; fPendHold[0] = &surfaces[1];
                fSwapTimer->setTimeoutUS(1);
            }
            return false;
        }
#endif
        present(rec); return true;
    }
    static void swapFired(void *, IOTimerEventSource *);
#endif
    int fLock = 0;
    uint8_t fPending[SWEET_FB_SWAP_REC_SIZE] = {7}, fVsyncRec[SWEET_FB_SWAP_REC_SIZE] = {};
    SweetSurface *fPendHold[4] = {&surfaces[0]};
#ifdef CHECK_SYNC_SCANOUT
    int gpuGateOpen(uint64_t);
#else
    int gpuGateOpen(uint64_t) {
        ++calls;
        if (fence == 2) { fence = 0; return 2; } // gpuGateOpen clears an expired fence
        return fence == 0 ? 1 : 0;
    }
#endif
    void present(uint8_t *record) {
        displayed = record[0];
#ifdef CHECK_PACING
        if (queueScan) { fScanoutQueuedAt = clock_now; flush = 1; fSwapScanID = 9; }
#endif
    }
};
static void IOLockUnlock(int) {}
// PENDING_METHOD
[[maybe_unused]] static void *IOMallocData(size_t n) { return std::malloc(n); }
[[maybe_unused]] static void IOFreeData(void *p, size_t) { std::free(p); }
static void queue_tick(Queue *fb, unsigned count) {
#ifdef CHECK_PACING
    // Run the whole production callback and account for vsync releases separately from early scans.
    unsigned prior = released;
    fb->fVsyncCount = count - 1;
    Queue::vsyncFired(fb, &fb->vsyncTimer);
    fb->releases += released - prior;
    released = prior;
#else
    // BEFORE_LOCK
    // QUEUE_BLOCK
    (void)dirty;
    for (auto *surface : taken) if (surface) ++fb->releases;
    // CANCEL_BLOCK
#endif
}
#ifdef CHECK_CANCELLED
static void wake_tests() {
    for (bool early : {false, true}) {
        Queue q;
        q.fSwapSync = true; q.fPendEpoch = 7; q.fence = 2;
        put32(q.fPending, 0x50, 9);
        display_status = 0;
        unsigned prior = released;
        clock_now += 500000001;
        if (early) Queue::swapFired(&q, &q.timer); else queue_tick(&q, 2);
        check(!q.fDirty && !q.fPendHold[0] && q.releases + released - prior == 1 && !q.displayed,
              "GPU timeout consumes and releases once");
        check(q.swapWaitInner(9) == kIOReturnBusy && q.fCancelID == 9 && !q.fSt.swapCancelled,
              "a still-writing GPU must not be retired on timeout");
        display_status = 1;
        queue_tick(&q, 4); queue_tick(&q, 6);
        check(q.swapWaitInner(9) == kIOReturnSuccess && q.fSwapDone == 8 && q.fSwapScanID == 8 &&
              q.fSt.swapCancelled == 1 && !q.fCancelID && !q.displayed,
              "idle vsync unblocks the last dropped wake swap without a false latch");
        q.fSwapNewest = q.fSwapScanID = 10; q.flush = 1;
        q.retireUnscanned(10, 7);
        check(q.swapWaitInner(10) == kIOReturnBusy && q.fSt.swapCancelled == 1,
              "the next normal direct scan must still wait for its latch");
        q.flush = 0; q.fSwapDone = 10;
        check(!q.swapWaitInner(10), "next real latch completes normally");
    }
    Queue q; q.fSwapSync = true; q.fPendEpoch = 7; q.fSwapScanID = 9; q.fSwapNewest = 11;
    put32(q.fPending, 0x50, 11);
    queue_tick(&q, 2); // present stub consumes a refused frame without programming a scan
    check(q.fCancelID == 11 && !q.swapReady(9) && !q.swapReady(10) && !q.swapReady(11),
          "do not skip an older live scan or a coalesced record ahead of it");
    q.fSwapDone = 9; queue_tick(&q, 4);
    check(q.swapReady(10) && q.swapReady(11) && !q.swapReady(12) && q.fSwapDone == 9,
          "cancel the gap only after the previous latch");
    q.retireUnscanned(12, 7); q.fSwapScanID = 13;
    check(!q.swapReady(13), "cancellation must never satisfy a newer submitted swap");
    Queue retry; retry.fSwapSync = true; display_status = 0;
    retry.retireUnscanned(9, 7); retry.fSwapScanID = 10; display_status = 1;
    retry.retireUnscanned(0, 0);
    check(!retry.fCancelID && !retry.fSt.swapCancelled && !retry.swapReady(10),
          "a replacement scan supersedes deferred cancellation");
    Queue wrap; wrap.fSwapSync = true; wrap.fSwapDone = wrap.fSwapScanID = UINT32_MAX - 1;
    display_status = -1; wrap.retireUnscanned(1, 7); display_status = 1;
    check(wrap.swapReady(UINT32_MAX) && wrap.swapReady(1) && !wrap.swapReady(2),
          "a lost GPU epoch permits cancellation across ID rollover");
    Queue disabled; disabled.retireUnscanned(9, 7); disabled.fSwapSync = true;
    disabled.fScanout = false; disabled.retireUnscanned(9, 7);
    disabled.fScanout = disabled.fLatePresent = true; disabled.retireUnscanned(9, 7);
    check(!disabled.fCancelledThrough, "immediate, copy and late-present paths unchanged");
    std::puts("PASS: wake drops, idle retry, GPU holds, no fake latch, direct scan, coalescing and rollover");
}
#endif
// SYNC_TESTS
// PACING_TESTS
static void queue_tests() {
#ifdef CHECK_CANCELLED
    wake_tests();
#ifdef CHECK_SYNC_SCANOUT
    sync_tests();
#endif
#ifdef CHECK_PACING
    pacing_tests();
#endif
    released = 0;
#endif
    Queue q;
    q.fence = 1;
    queue_tick(&q, 1);
    check(q.calls == 0, "tick outside flush cadence must not consume a fence");
    queue_tick(&q, 2);
    check(q.fDirty && q.releases == 0 && q.displayed == 0, "keep a frame still drawing");
    q.fence = 2;
    clock_now += 50000001;
    queue_tick(&q, 4);
    queue_tick(&q, 6);
    check(!q.fDirty && !q.fPendHold[0] && q.releases == 1 && !q.displayed,
          "an expired frame must not be presented after its fence clears");
    q.fDirty = true; q.fPending[0] = 8; q.fPendHold[0] = &surfaces[1];
    queue_tick(&q, 8);
    queue_tick(&q, 10);
    check(!q.fDirty && !q.fPendHold[0] && q.releases == 2 && q.displayed == 8,
          "present the next ready frame without retaining or releasing it twice");
#ifdef CHECK_DISPLAY_EPOCH
    check(q.fCurEpoch == q.fPendEpoch, "vsync must consume the generation of the pending frame");
#endif
#ifdef CHECK_SCAN_PENDING
    Queue pending;
    pending.flush = 1; pending.fScanoutQueuedAt = clock_now = 1000000;
    queue_tick(&pending, 2);
    check(pending.fDirty && !pending.calls && !pending.releases && !pending.displayed,
          "do not consume, copy, or unpin while a direct scan is waiting for VIG0");
    pending.fPending[0] = 12; pending.fPendHold[0] = &surfaces[1];
    pending.flush = 0x20000; clock_now += 16667000;
    queue_tick(&pending, 4);
    check(pending.fDirty && pending.fPendHold[0] == &surfaces[1] && !pending.calls,
          "CTL still pending: keep the newest queued swap");
    pending.flush = 2;
    queue_tick(&pending, 6);
    queue_tick(&pending, 8);
    check(!pending.fDirty && !pending.fScanoutQueuedAt && pending.displayed == 12 && pending.releases == 1,
          "an unrelated pipe cannot block the last swap after input stops");
    pending.fDirty = true; pending.fPendHold[0] = &surfaces[0]; pending.flush = 1;
    pending.fScanoutQueuedAt = clock_now; clock_now += 33333999;
    queue_tick(&pending, 10);
    check(pending.fDirty && pending.releases == 1, "guard spans two complete refresh intervals");
    pending.fPending[0] = 14; ++clock_now;
    queue_tick(&pending, 12);
    check(!pending.fDirty && pending.displayed == 14 && pending.releases == 2,
          "a stuck flush cannot postpone the existing fallback forever");
    pending.fScanoutQueuedAt = clock_now; pending.fEarly = false;
    check(!pending.scanoutBusy(), "no dependency on a missing early timer");
    Queue early;
    early.flush = 1; early.fScanoutQueuedAt = clock_now;
    Queue::swapFired(&early, &early.timer);
    check(early.fDirty && early.fPendHold[0] == &surfaces[0] && !early.calls && !released &&
          !early.displayed && early.timer.deadline > clock_now, "early path retains the swap and rearms");
    early.fPending[0] = 21; early.fPendHold[0] = &surfaces[1]; ++early.fPendEpoch;
    clock_now = early.timer.deadline; early.flush = 0;
    Queue::swapFired(&early, &early.timer);
    queue_tick(&early, 2);
    check(!early.fDirty && !early.fPendHold[0] && early.calls == 1 && released == 1 &&
          early.displayed == 21 && early.fCurEpoch == early.fPendEpoch && !early.releases,
          "early callback presents the newest swap exactly once before vsync");
    std::puts("PASS: early callback preserves holds, retries on latch and consumes once across vsync");
    std::puts("PASS: pending scan, newest swap, final idle frame, bounded fallback and timer failure");
#endif
    std::puts("PASS: vsync expires a swap once, never redisplays it, and presents its successor");
}
'''

SYNC_TESTS = r'''
static void sync_tests() {
    for (bool early : {false, true}) {
        auto take = [early](Queue &q) {
            if (early) Queue::swapFired(&q, &q.timer); else queue_tick(&q, 2);
        };
        Queue slow;
        slow.fSwapSync = true; slow.fPendEpoch = 7; slow.fence = 1;
        unsigned prior = released, votes = hints;
        for (unsigned age : {1000, 50001, 125000, 500000}) {
            clock_now = slow.fPendAbs + age * NSEC_PER_USEC;
            take(slow);
            check(slow.fDirty && slow.fPendHold[0] == &surfaces[0] && !slow.displayed &&
                  !slow.fSt.gpuDrops && slow.fPendFence == 12, "slow frame stays pinned through 500 ms");
        }
        slow.fence = 0; take(slow); take(slow);
        check(slow.displayed == 7 && !slow.fDirty && !slow.fPendHold[0] && slow.fSt.gpuSlowReady == 1 &&
              hints == votes + 1 && released - prior + slow.releases == 1, "slow frame opens once with one PM hint");

        Queue late;
        late.fSwapSync = true; late.fPendEpoch = 7; display_status = 0;
        late.fPendHold[3] = late.fPendHold[0]; late.fPendHold[0] = nullptr;
        prior = released; votes = hints;
        clock_now += 2000000;
        take(late);
        check(late.fDirty && late.fPendHold[3] && !late.displayed && late.fSt.gpuLateHolds == 1 &&
              (!early || late.timer.deadline == clock_now + 250000), "late work retries without consuming a layer");
        display_status = 1; clock_now += 250000; take(late); take(late);
        check(late.displayed == 7 && !late.fDirty && !late.fSt.gpuDrops && !late.fSt.gpuSlowReady &&
              hints == votes && released - prior + late.releases == 1, "late work drains once, no stale PM vote");

        Queue busy;
        busy.fSwapSync = true; busy.fPendEpoch = 7; display_status = 0;
        put32(busy.fPending, 0x50, 9);
        clock_now += 50000000; take(busy);
        check(busy.fDirty && busy.fSt.gpuLateHolds == 1, "late work has the original 50 ms window");
        ++clock_now; take(busy);
        check(!busy.fDirty && !busy.displayed && busy.fSt.gpuHoldTimeouts == 1 && busy.fSt.gpuDrops == 1 &&
              busy.fCancelID == 9 && !busy.swapReady(9), "unrelated load never extends the deadline or fakes a latch");
        display_status = 1; queue_tick(&busy, 4);
        check(busy.swapReady(9) && busy.fSwapDone == 8, "0316 idle retirement still releases the cancelled ID");

        for (unsigned pending : {0, 1}) {
            Queue reset;
            reset.fSwapSync = true; reset.fPendEpoch = 7; reset.fence = pending;
            gpu_epoch = 8; display_status = -1; take(reset);
            check(!reset.fDirty && !reset.displayed && reset.fSt.gpuDrops == 1 && !reset.fSt.gpuHoldTimeouts,
                  "epoch loss is a drop, not a timeout or a successful present");
            gpu_epoch = 7; display_status = 1;
        }
        Queue scan;
        scan.fSwapSync = scan.fLatchConfirm = scan.fZcFront = true;
        scan.fPendEpoch = 7; scan.fSwapScanID = 9; scan.fSwapNewest = 10;
        scan.fScanoutQueuedAt = clock_now;
        scan.fZcCount = 3; scan.fZcHeld[0] = scan.fZcHeld[2] = &surfaces[0]; scan.fZcHeld[1] = &surfaces[1];
        scan.fGuardAbs = 500000;
        unpins = 0; bounce_flush = &scan.flush; scan.clearOnWatch = true;
        take(scan); // first sample clear, second busy, watcher may already read clear again
        check(scan.fDirty && !scan.calls && scan.fScanoutQueuedAt && !scan.swapReady(9) && !unpins &&
              (!early || scan.timer.deadline > clock_now), "one clear cannot bypass a failed confirmation");
        scan.flush = 0; take(scan);
        check(scan.fDirty && !scan.calls && scan.fLatchSeenAbs && !unpins, "release guard precedes the next take");
        clock_now += scan.fGuardAbs; take(scan); take(scan);
        check(!scan.fDirty && scan.displayed == 7 && scan.fSwapDone == 9 && !scan.fScanoutQueuedAt &&
              scan.fSt.scLatched == 1 && scan.fZcCount == 1 && scan.fZcHeld[0] == &surfaces[0] && unpins == 2,
              "A/B/A keeps one live reference to A and latches exactly once");
    }
    Queue stuck;
    stuck.fSwapSync = true; stuck.fSwapScanID = 9; stuck.flush = 1;
    stuck.fScanoutQueuedAt = clock_now; clock_now += 33333999;
    check(stuck.scanoutBusy(), "two refresh intervals protect a queued scan");
    ++clock_now;
    check(!stuck.scanoutBusy() && !stuck.scanoutBusy() && stuck.fSt.scGuardTimeouts == 1 && !stuck.swapReady(9),
          "stalled-pipe escape does not confirm a latch");
    for (unsigned mode = 0; mode < 6; ++mode) {
        Queue other;
        other.fSwapSync = mode != 0; other.fSwapDepth = mode == 1 ? 2 : 1;
        other.fLatePresent = mode == 2; other.fEarly = mode != 3; other.fScanout = mode != 4;
        if (mode == 5) other.fPendHold[0] = nullptr;
        other.fence = 1;
        check(other.gpuGateOpen(other.fPendAbs + 50000001) == 2, "legacy modes and empty wake keep their old cap");
    }
    std::puts("PASS: 0317 slow/late gates, original deadlines, epoch loss, double sample, guard, A/B/A and rollback");
}
'''

PACING_TESTS = r'''
static void pacing_tests() {
    const uint64_t period = 16667000, base = 9000000000ull;
    auto enable = [](Queue &q) { q.fSwapSync = q.fVsyncAlign = true; q.fPendEpoch = 7; q.fFlushTicks = 1; };
    Queue q; enable(q); q.fDirty = false;
    clock_now = base;
    q.fOfficialLatchAnchor = base - 3000000;
    q.fPhaseAbs = q.fLastStamp = base - 1;
    queue_tick(&q, 1);
    check(q.client.stamp == base && q.vsyncTimer.deadline == base + period - 500000,
          "notify now, advance by at most 500 us despite a 2.5 ms error");
    for (unsigned i = 2; i <= 121; ++i) {
        uint64_t tick = q.vsyncTimer.deadline;
        clock_now = tick + (i % 4) * 100000;
        q.fOfficialLatchAnchor = tick - (i % 2 ? 4000000 : period - 2000000);
        queue_tick(&q, i);
        uint64_t expected = i % 2 ? tick + period - 500000 : tick + period + 500000;
        check(q.vsyncTimer.deadline == expected && q.client.stamp == clock_now,
              "alternating phase noise must not turn into an extra tick or stale stamp");
    }
    clock_now = q.vsyncTimer.deadline;
    q.fOfficialLatchAnchor = clock_now - 700000;
    queue_tick(&q, 122);
    check(q.vsyncTimer.deadline == clock_now + period - 100000, "halve a small phase error");
    for (int age : {-1, 17}) {
        clock_now = q.vsyncTimer.deadline;
        q.fOfficialLatchAnchor = age < 0 ? clock_now + 1 : clock_now - age * period - 3000000;
        queue_tick(&q, 123);
        check(q.vsyncTimer.deadline == clock_now + period, "ignore future or stale phase");
    }
    q.fOfficialLatchAnchor = 0;
    clock_now = q.vsyncTimer.deadline + 5 * period;
    queue_tick(&q, 124);
    check(q.vsyncTimer.deadline == clock_now + period, "no burst after a stalled work loop");
    clock_now = q.vsyncTimer.deadline + period / 2;
    q.fOfficialLatchAnchor = clock_now - 11000000;
    queue_tick(&q, 125);
    check(q.vsyncTimer.deadline == clock_now + period / 2, "never advance inside the half-period floor");
    uint64_t last = q.client.stamp;
    queue_tick(&q, 126);
    check(q.client.stamp == last + 1, "duplicate timer timestamp must advance");

    Queue asleep; enable(asleep); asleep.fPowerOff = asleep.fWatching = asleep.fLatchCoarseWake = true;
    asleep.fLastStamp = clock_now - 1;
    asleep.fOfficialLatchAnchor = asleep.fPhaseAbs = clock_now - period / 2;
    queue_tick(&asleep, 1);
    check(asleep.client.stamp == clock_now && asleep.fDirty && !asleep.displayed && !asleep.calls &&
          !asleep.fWatching && !asleep.fLatchCoarseWake && !asleep.fOfficialLatchAnchor,
          "sleep keeps time moving without consuming the wake frame");
    clock_now = asleep.vsyncTimer.deadline; asleep.fPowerOff = false;
    queue_tick(&asleep, 2);
    check(asleep.client.stamp == clock_now && asleep.vsyncTimer.deadline == clock_now + period &&
          asleep.displayed == 7 && asleep.releases == 1, "first wake frame must not follow the pre-sleep anchor");

    Queue scan; enable(scan); scan.queueScan = scan.fZc = scan.fLatchConfirm = true;
    queue_tick(&scan, 1);
    check(scan.fWatching && scan.timer.deadline > clock_now && !scan.swapReady(9),
          "vsync-submitted frame arms the latch watcher without faking completion");
    clock_now = scan.timer.deadline; scan.flush = 0;
    Queue::swapFired(&scan, &scan.timer);
    check(scan.swapReady(9) && scan.fSt.scLatched == 1 && !scan.fWatching, "watcher retires exactly once");

    for (unsigned mode = 0; mode < 9; ++mode) {
        Queue other; enable(other);
        other.fPaceSync = mode != 0; other.fOfficialLatch = mode != 1;
        other.fVsyncSmooth = mode == 2; other.fVsyncAlign = mode != 3;
        other.fSwapDepth = mode == 4 ? 2 : 1; other.fLatePresent = mode == 5;
        other.fEarly = mode != 6; other.fScanout = mode != 7; other.fSwapSync = mode != 8;
        check(!other.pacedScanout(), "do not change legacy pacing modes");
        if (!mode) {
            other.fDirty = false; other.fPhaseAbs = clock_now - 2000000;
            queue_tick(&other, 1);
            check(other.client.stamp == other.fPhaseAbs && other.vsyncTimer.deadline == other.fPhaseAbs + period,
                  "sweetfb_pace=0 restores 0317 stamps and rearming");
        }
    }
    std::puts("PASS: 0318 full vsync callback, bounded slew, stale phase, late ticks, watcher and rollback");

    for (unsigned mode = 0; mode < 7; ++mode) {
        Queue r; enable(r); r.refuse = true; r.transient = mode != 2; r.replace = mode == 3;
        r.fPaceSync = mode != 4; r.fPowerOff = mode == 5; r.fScanGpuBusy = true;
        if (mode == 6) clock_now += 50000000;
        unsigned prior = released;
        Queue::swapFired(&r, &r.timer);
        check(r.fDirty && !r.displayed && !r.fSt.gpuDrops, "keep the unscanned frame pending");
        if (mode == 3) {
            check(r.fPendHold[0] == &surfaces[1] && r.fPending[0] == 13 && released == prior + 1 &&
                  !r.fSt.scanRetries && r.timer.deadline == clock_now + 1000, "preserve replacement and its kick");
            continue;
        }
        check(r.fPendHold[0] == &surfaces[0] && released == prior, "no unpin on retry");
        if (mode >= 2) {
            check(!r.timer.deadline && !r.fSt.scanRetries, "no retry on static refusal, rollback, sleep or expiry");
            continue;
        }
        check(r.timer.deadline == clock_now + 250000 && r.fSt.scanRetries == 1, "prompt retry on transient busy");
        clock_now = r.timer.deadline; r.timer.deadline = 0;
        r.refuse = mode == 1;
        Queue::swapFired(&r, &r.timer);
        check(!r.timer.deadline && r.fSt.scanRetries == 1, "no repeated kick on another refusal");
        if (!mode) {
            check(r.displayed == 7 && !r.fDirty && released == prior + 1, "recovered before next vsync");
        } else {
            check(r.fDirty && !r.displayed && released == prior, "second refusal waits for normal vsync");
            queue_tick(&r, 1);
            check(r.displayed == 7 && !r.fDirty && r.releases == 1, "normal fallback still owns the slot");
        }
    }
    std::puts("PASS: 0318 single retry, preserved holds, replacement, refusal, sleep and 50 ms bound");
}
'''

TIMER_TESTS = r'''
static void timer_tests() {
    const uint64_t began = 1000000000;
    IOTimerEventSource timer;
    uint64_t scheduled = 0;
    clock_now = began + 4000000;
    rearm(&timer, scheduled, began, 16667, 16667, false);
    check(timer.deadline == began + 16667000, "copy time must not extend a refresh interval");
    clock_now = began + 33334000;
    rearm(&timer, scheduled, began + 16667000, 16667, 16667, false);
    check(timer.deadline == began + 50001000, "exactly overdue tick must be skipped");
    scheduled = 0;
    clock_now = began + 51000000;
    rearm(&timer, scheduled, began, 16667, 16667, false);
    check(timer.deadline == began + 66668000, "long overrun must skip all elapsed ticks");
    clock_now = began + 1000000;
    rearm(&timer, scheduled, began, 2500, 16667, true);
    check(timer.deadline == began + 2500000, "phase-aligned delay must be preserved");
    clock_now = began + 10000000;
    rearm(&timer, scheduled, began, 2500, 16667, true);
    check(timer.deadline == began + 19167000, "aligned overrun must retain its phase");
    const uint64_t aligned_deadline = scheduled;
    scheduled = 0;
    uint64_t tick = began;
    for (unsigned i = 0; i < 120; ++i) {
        const uint64_t callback = i == 0 ? tick : tick + 700000;
        clock_now = callback + 4000000;
        rearm(&timer, scheduled, callback, 16667, 16667, false);
        tick = timer.deadline;
    }
    check(tick - began == 120ull * 16667000, "120 late callbacks must not accumulate dispatch drift");
    scheduled = aligned_deadline;
    clock_now = began + 21000000;
    rearm(&timer, scheduled, began + 20000000, 16667, 16667, false);
    check(timer.deadline == began + 35834000, "loss of panel phase must preserve the scheduled cadence");
    std::puts("PASS: refresh phase, overruns, alignment, phase loss and repeated dispatch lag");
}
'''


def brightness_test(repo, tmp):
    # Exercise the real packet selection, write result and resume cache without MMIO.
    patches = repo / 'xnu/patches-11215'
    src = (patches / 'raphael_dsi.c').read_text()
    levels = src[src.index('static uint32_t rd_last_level'):src.index('static bool\nrd_enter(')]
    methods = src[src.index('static int\nrd_set_brightness('):src.index('int\nraphael_dsi_snapshot(')]
    methods = methods.replace('__asm__ volatile ("dsb sy" ::: "memory");', '')
    test = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include "raphael_dsi.h"
static bool armed = true, locked, fail;
static unsigned payload;
static int rd_last_error;
static bool rd_check_armed(void) { return armed; }
static bool rd_enter(void) { if (locked) return false; locked = true; return true; }
static void rd_leave(void) { assert(locked); locked = false; }
static int rd_map(void) { return 0; }
static int rd_wait_idle(void) { return 0; }
static void rd_collect(void) {}
static unsigned rd_rd(unsigned reg) {
    assert(locked);
    if (reg == RDS_INT_CTRL) return fail ? RDS_INT_ERROR : RDS_INT_CMD_MODE_DMA_DONE;
    return 0;
}
static void rd_wr(unsigned reg, unsigned val) {
    assert(locked);
    if (reg == RDS_TEST_PATTERN_GEN_CMD_DMA_INIT_VAL) payload = val;
}
static void IODelay(unsigned us) { (void)us; assert(false); }
// SOURCE
int main(void) {
    assert(raphael_dsi_set_brightness(2048) == EINVAL && !rd_writes);
    assert(!raphael_dsi_set_brightness(0) && !raphael_dsi_restore_brightness());
    assert(!rd_last_level && !rd_wake_level); /* never invent brightness */
    for (unsigned level = 2; level <= 2047; level += 5) {
        uint32_t words[2];
        assert(!raphael_dsi_set_brightness(level));
        assert(!raphael_dsi_set_brightness(0) && !rd_last_level && rd_wake_level == level);
        fail = true;
        assert(raphael_dsi_set_brightness(1) == EIO && rd_wake_level == level);
        fail = false;
        assert(!raphael_dsi_restore_brightness() && rd_last_level == level && !locked);
        assert(!raphael_dsi_pack_brightness(level, words) && words[1] == payload);
    }
    unsigned prior = rd_writes;
    locked = true; assert(raphael_dsi_restore_brightness() == EBUSY);
    locked = false; armed = false; assert(raphael_dsi_restore_brightness() == ENOTSUP);
    assert(prior == rd_writes);
    puts("PASS: DCS wake restores nonzero levels, respects zero, failed writes, contention and disable");
}
'''
    unit = tmp / 'wake.c'
    unit.write_text(test.replace('// SOURCE', levels + methods))
    binary = tmp / 'wake'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                    '-I', str(patches), str(unit), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--through", type=int)
    args = ap.parse_args()
    repo = Path(__file__).resolve().parents[2]
    checker = runpy.run_path(str(repo / "tools/raphael/check-patch-series.py"))
    with tempfile.TemporaryDirectory(prefix="raphael-fb-regression-") as tmp:
        tmp = Path(tmp)
        subprocess.run(["git", "init", "--quiet", str(tmp)], check=True)
        replay_args = argparse.Namespace(patch_dir=repo / "xnu/patches-11215",
                                         through=args.through, check_hunks_only=False)
        with redirect_stdout(io.StringIO()):
            status = checker["replay"](replay_args, {"iokit/Kernel/arm/SweetFramebuffer.cpp"}, tmp)
        if status:
            return status
        if args.through is None or args.through >= 316:
            brightness_test(repo, tmp)
        source = (tmp / "iokit/Kernel/arm/SweetFramebuffer.cpp").read_text()
        present = source.split("void\nAppleCLCD::present(const uint8_t *rec)\n", 1)[1]
        present = "void\nAppleCLCD::present(const uint8_t *rec)\n" + present.split(
            "\nbool\nIOMobileFramebufferUserClient::initWithTask", 1)[0]
        helper = ""
        has_timer = "static void\nsweet_fb_rearm_vsync(" in source
        if has_timer:
            helper = "static void\nsweet_fb_rearm_vsync(" + source.split(
                "static void\nsweet_fb_rearm_vsync(", 1)[1].split(
                    "\nvoid\nAppleCLCD::vsyncFired", 1)[0]
            anchored = "uint64_t &scheduled" in helper
            call = ("sweet_fb_rearm_vsync(sender, fb->fNextVsyncAbs, now, nextUS, fb->fVsyncUS, panelAligned);"
                    if anchored else "sweet_fb_rearm_vsync(sender, now, nextUS, fb->fVsyncUS);")
            paced = args.through is None or args.through >= 318
            normal_call = call[:-2] + ',\n\t    paced, fb->fOfficialLatchAnchor);' if paced else call
            if source.count(call) != (1 if paced else 2) or normal_call not in source:
                raise AssertionError("both vsync callback exits must use the deadline helper")
            invocation = (
                "sweet_fb_rearm_vsync(timer, scheduled, began, delay, period, aligned);"
                if anchored else
                "sweet_fb_rearm_vsync(timer, began, aligned ? delay : period, period); scheduled = timer->deadline;"
            )
            helper += ("\nstatic void rearm(IOTimerEventSource *timer, uint64_t &scheduled, "
                       "uint64_t began, uint32_t delay, uint32_t period, bool aligned) {\n    "
                       + invocation + "\n}\n")
        harness = HARNESS.replace("// IMPLEMENTATION", helper + present)
        if args.through is None or args.through >= 311:
            harness = '#define CHECK_DISPLAY_EPOCH\n' + harness
        if args.through is None or args.through >= 299:
            vsync = source.split("AppleCLCD::vsyncFired(OSObject *owner", 1)[1]
            queue = vsync.split("\n\t\treturn;\n\t}\n", 1)[1].split("\n\tif (fb->fZc)", 1)[0]
            harness = harness.replace("// VSYNC_FIXTURE", VSYNC_FIXTURE.replace("// QUEUE_BLOCK", queue))
            if args.through is None or args.through >= 312:
                method = runpy.run_path(str(repo / 'tools/raphael/test-official-gpu.py'))['method']
                busy = method(source, 'bool\nAppleCLCD::scanoutBusy(void)')
                early = method(source, 'void\nAppleCLCD::swapFired(OSObject *owner, IOTimerEventSource *)')
                # Use only register definitions already in scope at the production method.
                regs = re.findall(r'^#define SWEET_MDP_CTL(?:0|_FLUSH)\s+.*$', source[:source.index(busy)], re.M)
                if len(regs) != 2:
                    raise AssertionError('missing CTL register definitions before scanoutBusy')
                if args.through is None or args.through >= 316:
                    retire = method(source, 'void\nAppleCLCD::retireUnscanned(')
                    ready = method(source, 'bool\nAppleCLCD::swapReady(')
                    wait = method(source, 'IOReturn\nAppleCLCD::swapWaitInner(')
                    call = 'fb->retireUnscanned(consumedID, consumedEpoch);'
                    assert vsync.index('sweet_hold_release(taken);') < vsync.index(call) < vsync.index('fb->statsTick(now);')
                    assert early.index('sweet_hold_release(taken);') < early.index('fb->retireUnscanned(expired, epoch);')
                    harness = '#include <initializer_list>\n#define CHECK_CANCELLED\n' + harness.replace('// CANCEL_BLOCK', call)
                    early += '\n' + retire + '\n' + ready + '\n' + wait
                if args.through is None or args.through >= 317:
                    before = method(vsync, 'if (!fb->fPowerOff && fb->fScanoutQueuedAt && fb->syncScanout())')
                    assert vsync.index(before) < vsync.index('IOLockLock(fb->fLock);')
                    harness = '#define CHECK_SYNC_SCANOUT\n' + harness.replace('// BEFORE_LOCK', before)
                    harness = harness.replace('// SYNC_TESTS', SYNC_TESTS)
                    for sig in ('bool\nAppleCLCD::syncScanout(void) const', 'int\nAppleCLCD::gpuGateOpen(',
                                'bool\nAppleCLCD::latchedNow(void)', 'void\nAppleCLCD::zcPoll('):
                        early += '\n' + method(source, sig)
                if args.through is None or args.through >= 318:
                    assert 'fPendRetried = false;' in method(source, 'void\nAppleCLCD::swap(')
                    early += '\n' + method(source, 'bool\nAppleCLCD::pacedScanout(void) const')
                    early += '\n' + method(source, 'void\nAppleCLCD::vsyncFired(')
                    harness = '#define CHECK_PACING\n' + harness.replace('// PACING_TESTS', PACING_TESTS)
                bodies = (busy + '\n' + early).replace('AppleCLCD', 'Queue').replace('OSObject *', 'void *')
                harness = '#define CHECK_SCAN_PENDING\n' + harness.replace('// CTL_DEFINES', '\n'.join(regs))
                harness = harness.replace('// PENDING_METHOD', bodies)
            harness = harness.replace("// RUN_VSYNC", "queue_tests();")
        harness = harness.replace("// TIMER_TESTS", TIMER_TESTS if has_timer else "")
        harness = harness.replace("// RUN_TIMER", "timer_tests();" if has_timer else "")
        cpp = tmp / "test.cpp"
        cpp.write_text(harness)
        binary = tmp / "test-fb"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-Wall", "-Wextra",
                        str(cpp), "-o", str(binary)], check=True)
        return subprocess.run([str(binary)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())

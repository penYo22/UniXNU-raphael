#!/usr/bin/env python3
"""Replay and exercise the actual official-helper bindings, with host IOKit stubs.

This verifies control flow and allocation fallback, not an Apple kernel build,
hardware timing, rendering, or FPS. No device or network operations.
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

GPU = 'iokit/Kernel/arm/SweetAdreno.cpp'
FB = 'iokit/Kernel/arm/SweetFramebuffer.cpp'
HEADERS = ('NativeAdrenoHandleIndex.h', 'NativeLatchSchedule.h')

HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <cstring>
#include <map>
#include <string>
#include "NativeAdrenoHandleIndex.h"
#include "NativeLatchSchedule.h"
constexpr unsigned GEM_MAX = 4096;
struct SweetSurface { unsigned identity = 0; };
struct sweet_gem { void *md = nullptr; SweetSurface *surface = nullptr; };
struct SweetAdrenoUserClient {
    sweet_gem *fGems;
    NativeAdrenoHandleIndex fSurfaceIndex;
    sweet_gem *surfaceGem(SweetSurface *surface);
};
// SURFACE_METHOD
static uint64_t clock_now;
static unsigned unexpected_calls;
constexpr uint64_t NSEC_PER_USEC = 1000, NSEC_PER_SEC = 1000000000;
constexpr uintptr_t SWEET_MDP_CTL0 = 0, SWEET_MDP_CTL_FLUSH = 0;
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0, kIOReturnBusy = -1;
static std::map<std::string, int> boot_args;
static bool PE_parse_boot_argn(const char *name, void *out, size_t size) {
    const auto it = boot_args.find(name);
    if (it == boot_args.end()) return false;
    assert(size == sizeof(int)); std::memcpy(out, &it->second, size); return true;
}
static void IOLog(const char *, ...) {}
#define OSSafeReleaseNULL(P) do { (P) = nullptr; } while (0)
static uint64_t mach_absolute_time() { return clock_now; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = ns; }
static void delay_for_interval(unsigned, uint64_t) { ++unexpected_calls; assert(false); }
struct Timer {
    uint64_t deadline = 0;
    unsigned legacy_calls = 0;
    void setTimeoutUS(uint32_t us) { deadline = clock_now + uint64_t(us) * 1000; ++legacy_calls; }
    void wakeAtTime(uint64_t when) { deadline = when; }
};
struct AppleCLCD {
    uint32_t reg = 0;
    uintptr_t fMdp = reinterpret_cast<uintptr_t>(&reg);
    uint32_t fLastFlush = 1, fVsyncUS = 16667;
    bool fWatching = false, fOfficialLatch = false, fVsyncAlign = false, fPaceSync = false;
    bool fLatchCoarseWake = false, fEarly = false, fScanout = false, fSwapSync = false, fPowerOff = false;
    bool fScanCopy = false, fScanGpu = false, fVsyncSmooth = false, fLatchConfirm = false, fNoReplace = false;
    int fScanBlitT = 0, fScanPanel = 0, fScanQueued = 0;
    uint32_t fSwapDepth = 0, fSwapNewest = 9;
    uint64_t fOfficialLatchAnchor = 0, fPhaseAbs = 0, fPeriodAbs = 0, fGuardAbs = 0;
    uint64_t phase = 0;
    unsigned phase_calls = 0;
    struct { uint64_t swapWaits = 0, swapWaitAbs = 0, swapWaitTimeouts = 0; } fSt;
    Timer timer;
    Timer *fSwapTimer = &timer;
    void initOfficial() { // OFFICIAL_INIT
    }
    void initPacing() { // PACING_INIT
    }
    void swapTimerFailed() { // TIMER_FAILURE
    }
    void productionNotePhase(uint64_t obs);
    void notePhase(uint64_t when) { productionNotePhase(when); phase = fPhaseAbs; ++phase_calls; }
    bool swapReady(uint32_t) { ++unexpected_calls; assert(false); return false; }
    IOReturn swapWaitInner(uint32_t id);
    void latchWatch();
};
// LATCH_METHOD
// PHASE_METHOD
// SWAPWAIT_METHOD
static void surface_tests() {
    std::array<sweet_gem, GEM_MAX> gems{};
    std::array<SweetSurface, GEM_MAX> surfaces{};
    SweetAdrenoUserClient client{gems.data(), {}};
    // Allocation failure must leave the original linear search operational.
    test_fail_alloc = true;
    assert(!client.fSurfaceIndex.allocate());
    gems[4095] = {&gems, &surfaces[0]};
    assert(client.surfaceGem(&surfaces[0]) == &gems[4095]);
    assert(client.surfaceGem(nullptr) == nullptr);
    test_fail_alloc = false;
    assert(client.fSurfaceIndex.allocate());
    assert(client.surfaceGem(&surfaces[0]) == &gems[4095]);
    // Stale index and cleared slots must not return another surface's BO.
    client.fSurfaceIndex.insert(reinterpret_cast<uintptr_t>(&surfaces[0]), 123);
    assert(client.surfaceGem(&surfaces[0]) == &gems[4095]);
    gems[4095] = {};
    assert(client.surfaceGem(&surfaces[0]) == nullptr);
    gems[13] = {&gems, &surfaces[0]};
    assert(client.surfaceGem(&surfaces[0]) == &gems[13]);
    client.fSurfaceIndex.erase(reinterpret_cast<uintptr_t>(&surfaces[0]));
    gems[13] = {};
    // Fill, grow, collide, erase and reuse all 4096 slots against a linear oracle.
    for (unsigned i = 0; i < GEM_MAX; ++i) {
        gems[i] = {&gems, &surfaces[i]};
        (void)client.fSurfaceIndex.insert(reinterpret_cast<uintptr_t>(&surfaces[i]), i);
    }
    uint32_t rng = 0x640740;
    for (unsigned n = 0; n < 24000; ++n) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        unsigned i = rng % GEM_MAX;
        if (n % 3 == 0) {
            client.fSurfaceIndex.erase(reinterpret_cast<uintptr_t>(&surfaces[i]));
            gems[i] = {};
        } else if (n % 3 == 1) {
            gems[i] = {&gems, &surfaces[i]};
            (void)client.fSurfaceIndex.insert(reinterpret_cast<uintptr_t>(&surfaces[i]), i);
        }
        sweet_gem *expected = nullptr;
        for (auto &g : gems) if (g.md && g.surface == &surfaces[i]) { expected = &g; break; }
        assert(client.surfaceGem(&surfaces[i]) == expected);
    }
    // Refused growth retains existing entries and misses still use linear fallback.
    test_fail_alloc = true;
    for (unsigned i = 0; i < GEM_MAX; ++i) {
        gems[i] = {&gems, &surfaces[i]};
        assert(client.surfaceGem(&surfaces[i]) == &gems[i]);
    }
    test_fail_alloc = false;
    client.fSurfaceIndex.release();
    std::puts("PASS actual surfaceGem: allocation failure, stale hits, 24000 oracle operations, 4096-slot reuse");
}
static void initialization_tests() {
    unsigned cases = 0;
    for (int early : {0, 1}) for (int scanout : {0, 1}) for (int copy : {0, 1, 2})
    for (int ss : {-1, 0, 1}) for (int va : {-1, 0, 1})
    for (int official : {-1, 0, 1}) for (int depth : {-1, 0, 1, 2}) {
        boot_args.clear();
        boot_args["sweetfb_scancopy"] = copy;
        if (ss != -1) boot_args["sweetfb_swapsync"] = ss;
        if (va != -1) boot_args["sweetfb_vsyncalign"] = va;
        if (official != -1) boot_args["sweetfb_officiallatch"] = official;
        if (depth != -1) boot_args["sweetfb_swapdepth"] = depth;
        AppleCLCD fb;
        fb.fEarly = early != 0; fb.fScanout = scanout != 0;
        fb.initOfficial(); fb.initPacing();
        const bool expected_sync = early && (ss == -1 ? !scanout : ss != 0);
        const bool expected_align = early && (expected_sync || scanout) && va != 0;
        assert(fb.fSwapSync == expected_sync);
        assert(fb.fScanCopy == (early && !scanout && copy));
        assert(fb.fScanGpu == (early && !scanout && copy == 2));
        assert(fb.fVsyncAlign == expected_align);
        assert(fb.fOfficialLatch == (official != 0) && fb.fPaceSync);
        assert(fb.fSwapDepth == (depth == -1 || depth > 1 ? 2u : 1u));
        clock_now = 1000000000; const auto start = clock_now;
        if (!expected_sync) {
            assert(fb.swapWaitInner(9) == kIOReturnSuccess);
            assert(clock_now == start && unexpected_calls == 0 && fb.fSt.swapWaits == 0);
        }
        fb.latchWatch(); assert(fb.phase_calls == 0); // no observed busy flush
        fb.reg = 1; fb.latchWatch();
        const uint64_t poll = expected_align && official != 0 ? 150000 : 500000;
        assert(fb.timer.deadline == clock_now + poll);
        clock_now = fb.timer.deadline; fb.reg = 0; fb.latchWatch();
        assert(fb.phase_calls == (expected_align ? 1u : 0u));
        if (expected_align) assert(fb.fPhaseAbs == clock_now - poll / 2);
        fb.swapTimerFailed();
        assert(!fb.fEarly && !fb.fVsyncAlign && !fb.fScanGpu && fb.fSwapTimer == nullptr);
        const uint64_t failed_at = clock_now;
        assert(fb.swapWaitInner(9) == kIOReturnSuccess && clock_now == failed_at);
        assert(unexpected_calls == 0 && fb.fSt.swapWaits == 0);
        ++cases;
    }
    assert(cases == 1296);
    boot_args.clear();
    boot_args["sweetfb_pace"] = 0;
    AppleCLCD legacy;
    legacy.initOfficial();
    assert(!legacy.fPaceSync && legacy.fOfficialLatch);
    std::puts("PASS actual pacing initialization: 1296 argument combinations, direct scan vs copy, phase gates, timer failure");
}
static void latch_tests() {
    boot_args.clear();
    AppleCLCD fb;
    fb.fEarly = true; fb.fScanout = true; fb.initOfficial(); fb.initPacing();
    assert(!fb.fSwapSync && fb.fVsyncAlign && fb.fOfficialLatch);
    clock_now = 1000000000;
    // A timer callback without a hardware flush must not fabricate a panel latch.
    fb.latchWatch(); assert(fb.phase_calls == 0);
    fb.reg = 1;
    fb.latchWatch();
    assert(fb.fWatching && !fb.fLatchCoarseWake && fb.timer.deadline == clock_now + 150000);
    clock_now = fb.timer.deadline;
    fb.reg = 0; fb.latchWatch();
    assert(!fb.fWatching && fb.phase_calls == 1 && fb.phase == clock_now - 75000);
    const uint64_t first = clock_now;
    clock_now = first + 2000000; fb.reg = 1; fb.latchWatch();
    assert(fb.fLatchCoarseWake && fb.timer.deadline == first + 16667000 - 300000);
    // A late coarse wake cannot train the phase; the next frame reacquires it.
    clock_now = fb.timer.deadline + 1000000; fb.reg = 0; fb.latchWatch();
    assert(fb.fOfficialLatchAnchor == 0 && fb.phase_calls == 1);
    fb.reg = 1; fb.latchWatch();
    assert(!fb.fLatchCoarseWake && fb.timer.deadline == clock_now + 150000);
    clock_now = fb.timer.deadline; fb.reg = 0; fb.latchWatch();
    assert(fb.phase_calls == 2);
    clock_now += 2000000; fb.reg = 1; fb.latchWatch(); assert(fb.fLatchCoarseWake);
    clock_now = fb.timer.deadline; fb.latchWatch();
    assert(!fb.fLatchCoarseWake && fb.timer.deadline == clock_now + 150000);
    clock_now = fb.timer.deadline; fb.reg = 0; fb.latchWatch(); assert(fb.phase_calls == 3);
    // Old boot-argument path keeps its 500 us poll and 250 us midpoint.
    fb.fOfficialLatch = false; fb.reg = 1; fb.latchWatch();
    assert(fb.timer.deadline == clock_now + 500000);
    clock_now = fb.timer.deadline; fb.reg = 0; fb.latchWatch();
    assert(fb.phase == clock_now - 250000);
    fb.fOfficialLatch = true; fb.fVsyncAlign = false; fb.reg = 1; fb.latchWatch();
    assert(fb.timer.deadline == clock_now + 500000);
    unsigned before = fb.phase_calls; clock_now = fb.timer.deadline; fb.reg = 0; fb.latchWatch();
    assert(fb.phase_calls == before);
    std::puts("PASS actual latchWatch: hardware bits, fine/coarse handoff, overshoot recovery, legacy rollback");
}
int main() { surface_tests(); initialization_tests(); latch_tests(); }
'''

SHIM = r'''
#pragma once
#include <cstdlib>
static bool test_fail_alloc;
static void *test_alloc(size_t n) { return test_fail_alloc ? nullptr : std::calloc(1, n); }
#define IONewData(T, N) static_cast<T *>(test_alloc(sizeof(T) * (N)))
#define IODeleteData(P, T, N) std::free(P)
'''


def method(source, signature):
    if source.count(signature) != 1:
        raise AssertionError('Exact production method missing: ' + signature)
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    pos = opening + 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]


def initialization(source):
    start = source.index('int ss = 1, va = 1, depth = 2;')
    assignment = source.index('fVsyncAlign = ', start)
    end = source.index(';', assignment) + 1
    pacing = source[start:end]
    official = source[source.index('uint32_t officialLatch = 1;'):source.index('\n\tPE_Video video;')]
    failure = method(source, 'if (fSwapTimer == NULL || fWorkLoop->addEventSource(fSwapTimer) != kIOReturnSuccess)')
    failure = failure[failure.index('{') + 1:failure.rindex('}')]
    assert source.count('fVsyncAlign = ') == 2 and 'fVsyncAlign = false;' in failure
    return official, pacing, failure


def stats_test(tmp, source, cache, compiler, sanitize):
    header = tmp / 'bsd/sys/sweet_fb_stats.h'
    assert re.search(r'^#define SWEET_FB_STATS_TEXT_MAX 2048$', header.read_text(), re.M)
    fb_include = re.search(r'^#include "([^"]*sweet_fb_stats.h)"$', source, re.M).group(0)
    cache_include = re.search(r'^#include "([^"]*sweet_fb_stats.h)"$', cache, re.M).group(0)
    for relative, line in [('iokit/Kernel/arm', fb_include), ('bsd/dev', cache_include)]:
        include_path = re.search(r'"([^"]+)"', line).group(1)
        assert (tmp / relative / include_path).resolve() == header.resolve()
    producer_limit = re.search(r'^#define SWEET_FB_STATS_MAX\s+SWEET_FB_STATS_TEXT_MAX$', source, re.M).group(0)
    receiver_limit = re.search(r'^#define SWEET_FB_TEXT_MAX\s+SWEET_FB_STATS_TEXT_MAX$', cache, re.M).group(0)
    start = source.index('snprintf(line, sizeof(line),') + len('snprintf(line, sizeof(line),')
    end = source.index('\n\t    mode, hz,', start)
    literals = source[start:end].rstrip().removesuffix(',')
    conversions = re.findall(r'%(?:[0-9]+)?(llu|u|d|s)', literals)
    strings = iter(['direct', 'translate-or-unknown', 'tracked'])
    maximum = {'llu': 'ULLONG_MAX', 'u': 'UINT_MAX', 'd': 'INT_MIN'}
    values = [repr(next(strings)).replace("'", '"') if conversion == 's' else maximum[conversion]
              for conversion in conversions]
    assert 'swap_cancelled=%llu ' in literals and 'c.swapCancelled,' in source
    assert 'gpu_late_holds=%llu gpu_slow_ready=%llu scan_guard_timeouts=%llu ' in literals
    assert 'c.gpuLateHolds, c.gpuSlowReady, c.scGuardTimeouts,' in source
    assert 'scan_retries=%llu ' in literals and 'c.scanRetries,' in source
    assert len(conversions) == 78 and sum(kind == 's' for kind in conversions) == 3
    publish = method(cache, 'void\nsweet_fb_stats_publish(const char *text)')
    handler = method(cache, 'static int sweet_fb_sysctl SYSCTL_HANDLER_ARGS')
    cache_source = tmp / 'bsd/dev/stats-cache-test.c'
    cache_source.write_text('''#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
''' + cache_include + '\n' + receiver_limit + '''
static char sweet_fb_text[2][SWEET_FB_TEXT_MAX];
static volatile unsigned sweet_fb_cur, sweet_fb_have;
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1 __attribute__((unused)), void *arg2 __attribute__((unused)), void *req)
static int sysctl_handle_string(void *oidp, char *buf, size_t size, void *req) {
    (void)oidp; memcpy(req, buf, size); return 0;
}
''' + publish + '\n' + handler + '''
void test_stats_read(char *out) { assert(sweet_fb_sysctl(NULL, NULL, NULL, out) == 0); }
''')
    producer_source = tmp / 'iokit/Kernel/arm/stats-producer-test.cpp'
    producer_source.write_text('''#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
''' + fb_include + '\n' + producer_limit + '''
extern "C" void sweet_fb_stats_publish(const char *text);
extern "C" void test_stats_read(char *out);
int main() {
    char line[SWEET_FB_STATS_MAX + 16], received[SWEET_FB_STATS_MAX + 16];
    std::memset(line, 'Z', sizeof(line)); std::memset(received, 'Z', sizeof(received));
    test_stats_read(received); assert(std::strcmp(received, "sweet_fb v1 mode=off\\n") == 0);
    const int length = std::snprintf(line, SWEET_FB_STATS_MAX,
''' + literals + ',\n' + ', '.join(values) + ''');
    assert(length > 1023 && static_cast<size_t>(length) < SWEET_FB_STATS_MAX);
    assert(std::strlen(line) == static_cast<size_t>(length));
    const char *tail = "scanout_us_max=18446744073709551615\\n";
    assert(std::strcmp(line + length - std::strlen(tail), tail) == 0);
    for (unsigned pass = 0; pass != 3; ++pass) {
        sweet_fb_stats_publish(line); test_stats_read(received);
        assert(std::strcmp(line, received) == 0);
    }
    for (unsigned i = SWEET_FB_STATS_MAX; i < sizeof(line); ++i) {
        assert(line[i] == 'Z' && received[i] == 'Z');
    }
    std::printf("PASS actual stats format/publisher/sysctl: %d bytes including all type maxima; capacity %u; source-relative shared header\\n", length + 1, unsigned(SWEET_FB_STATS_MAX));
}
''')
    common = ['-O1', '-g', '-Wall', '-Wextra', '-Werror']
    if sanitize:
        common += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    obj = tmp / 'stats-cache-test.o'
    subprocess.run([compiler, '-x', 'c', '-std=c11', '-D_POSIX_C_SOURCE=200809L',
                    '-Wno-unknown-pragmas', *common, '-c', str(cache_source), '-o', str(obj)], check=True)
    binary = tmp / 'stats-roundtrip'
    subprocess.run([compiler, '-std=c++17', *common, str(producer_source), str(obj), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)


def cpu_steering_test(tmp, cpu, compiler, flags):
    state = cpu[cpu.index('#define CPUFREQ_ENABLE '):cpu.index('static inline uint32_t\ncf_rd(')]
    funcs = [method(cpu, sig) for sig in ('static void\ncf_amp_setup(', 'static void\ncf_thread(',
             'static int\ncf_percent_arg(', 'void\nsweet_cpufreq_max(', 'void\nsweet_input_boost(')]
    (tmp / 'sweet-cpu-state.inc').write_text(state)
    (tmp / 'sweet-cpu.inc').write_text('\n'.join(funcs))
    src = Path(__file__).with_name('test-raphael-steering.c')
    binary = tmp / 'steering'
    subprocess.run([compiler, '-x', 'c', '-std=gnu11', *flags[1:], '-Wno-missing-field-initializers',
                    '-I' + str(tmp), str(src), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)


def display_wait_test(tmp, fb, gpu, compiler, flags):
    # Replay actual C governor code and link the display gate from C++.
    code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define NSEC_PER_MSEC 1000000ULL
#define GPU_NLEVELS 6
typedef int *event_t;
static int a630_pm_chan, a630_gov, a630_awake=1, a630_stamps;
static uint32_t a630_input_level=4, a630_input_votes, a630_level=1, a630_level_max=5;
static uint32_t a630_boost_level=3, gov_prev_submits, gov_rate, gov_low_windows;
static uint64_t a630_input_until, gov_win_ns, gov_win_busy_ns, gov_busy_pct, gov_boost_until;
static struct { uint32_t submissions, seqno; } a630_dev;
static struct board { bool a640; } board, *gb=&board;
static unsigned wakes, changes, completed;
static int knob, burst_knob = -1;
static void PE_parse_boot_argn(const char *name, int *out, unsigned size) {
    if(!__builtin_strcmp(name,"sweetgpuburst")) {
        assert(size==sizeof(int));
        if(burst_knob != -1) *out=burst_knob;
        return;
    }
    assert(!__builtin_strcmp(name,"sweetgpuwait") && size==sizeof(int));
    if(knob != -1) *out=knob;
}
static uint64_t now=50000000;
static uint64_t mach_absolute_time(void) { return now; }
static void nanoseconds_to_absolutetime(uint64_t ns,uint64_t *out) { *out=ns; }
static uint64_t gpu_busy_collect(void) { assert(false); return 0; }
static bool sweet_gpu_fence_done(uint32_t fence) { return (int32_t)(completed-fence)>=0; }
bool sweet_gpu_fence_passed(uint32_t fence) { return !fence || sweet_gpu_fence_done(fence); }
static void thread_wakeup(event_t p) { assert(p==&a630_pm_chan); ++wakes; }
static bool gpu_set_level(unsigned level) {
    assert(a630_awake && a630_gov && level && level <= a630_level_max);
    a630_level=level; ++changes; return true;
}
// DECLARATIONS
static unsigned configure(bool raphael, int gov, int mode, int setting) {
    a640_display_level=a640_burst_level=0;
    a640_burst_last=a640_burst_until=0;
    gb->a640=raphael; a630_gov=gov; knob=setting;
    // INIT
    return a640_display_level;
}
// FUNCTIONS
extern int gate(unsigned fence, unsigned age_us, bool scanout, bool fresh);
int main(void) {
    assert(!configure(false,1,8,-1) && !configure(true,1,7,-1));
    assert(!configure(true,0,8,-1) && !configure(true,1,8,6));
    assert(!configure(true,1,8,0));
    assert(gate(1,2000,true,true)==0 && !wakes);
    assert(configure(true,1,8,-1)==4);
    assert(gate(1,999,true,true)==0 && !wakes);
    assert(gate(1,1000,true,false)==0 && wakes==1 && !changes);
    assert(gate(1,1250,true,false)==0 && a640_display_hints==1);
    completed=1;
    assert(!gpu_interactive_tick(0) && !changes); /* finished before PM ran */
    assert(gate(1,3000,true,false)==1);
    assert(gate(2,3000,false,true)==0 && gate(2,50001,true,true)==2 && wakes==1);
    assert(gate(3,2000,true,true)==0 && gate(4,2000,true,true)==0 && wakes==2);
    completed=3;
    unsigned floor=gpu_interactive_tick(0);
    assert(floor==4 && changes==1 && a640_display_votes==1 && !a630_input_votes);
    gov_low_windows=1;
    gpu_gov_tick(100*NSEC_PER_MSEC,floor);
    assert(a630_level==4 && changes==1); /* quiet window cannot undo this vote */
    assert(!gpu_interactive_tick(1));
    gpu_gov_tick(100*NSEC_PER_MSEC,0); gpu_gov_tick(100*NSEC_PER_MSEC,0);
    assert(a630_level==3); /* normal downclock resumes */
    a630_level_max=2; a630_level=1;
    assert(configure(true,1,8,5)==2);
    sweet_gpu_display_wait(5);
    assert(gpu_interactive_tick(2)==2 && a630_level==2);
    a630_awake=0; a630_level=1; sweet_gpu_display_wait(6);
    assert(!gpu_interactive_tick(3) && a630_level==1);
    a630_awake=1; a630_input_until=100; a630_level_max=5;
    sweet_gpu_display_wait(7); gpu_interactive_tick(4);
    assert(a630_level==4 && a630_input_votes==1 && a640_display_votes==2);
    sweet_gpu_display_wait(8); a630_gov=0;
    assert(!gpu_interactive_tick(5));

    wakes=changes=0; a630_level=1; a630_input_until=0;
    configure(false,1,8,-1); a640_burst_submit();
    configure(true,1,7,-1); a640_burst_submit();
    configure(true,0,8,-1); a640_burst_submit();
    burst_knob=0; configure(true,1,8,-1); a640_burst_submit();
    burst_knob=-1; a630_boost_level=0; configure(true,1,8,-1); a640_burst_submit();
    assert(!wakes && !a640_burst_level);
    a630_boost_level=3; configure(true,1,8,0);
    a630_dev.seqno=completed=10;
    a640_burst_submit();
    assert(wakes==1 && a640_burst_level==3 && !gpu_interactive_tick(now) && !changes);
    uint64_t deadline=now+50*NSEC_PER_MSEC;
    assert(a640_burst_until==deadline);
    ++a630_dev.seqno;
    now+=NSEC_PER_MSEC; a640_burst_submit();
    assert(wakes==1 && a640_burst_until==deadline && !changes);
    assert(gpu_interactive_tick(now)==3 && a630_level==3 && a640_burst_votes==1);
    assert(gpu_interactive_tick(deadline-1)==3 && changes==1);
    assert(!gpu_interactive_tick(deadline));
    a630_level=1; now+=100*NSEC_PER_MSEC-1; a640_burst_submit();
    assert(wakes==1 && !gpu_interactive_tick(now));
    now+=100*NSEC_PER_MSEC; a640_burst_submit();
    assert(wakes==2);
    a630_awake=0; assert(!gpu_interactive_tick(now));
    a630_awake=1; a630_input_until=now+1;
    assert(gpu_interactive_tick(now)==3 && a630_level==4 && a640_burst_votes==1);
    now+=100*NSEC_PER_MSEC; a640_burst_submit();
    assert(wakes==2); /* already above the floor */
    a630_level=1; a630_level_max=2; configure(true,1,8,-1); a640_burst_submit();
    assert(a640_burst_level==2 && gpu_interactive_tick(now)==2 && a630_level==2);
    a630_gov=0; a630_level=1; now+=NSEC_PER_MSEC;
    assert(!gpu_interactive_tick(now) && a630_level==1);
}
'''
    decl = '\n'.join(line for line in gpu.splitlines() if line.startswith((
        'static uint32_t a640_display_', 'static uint32_t a640_burst_', 'static uint64_t a640_burst_')))
    init = method(gpu, 'if (gb->a640 && a630_gov && mode == 8)')
    funcs = '\n'.join(method(gpu, sig) for sig in (
        'static void\na640_burst_submit(void)', 'void\nsweet_gpu_display_wait(uint32_t fence)',
        'static unsigned\ngpu_input_floor(uint64_t now)',
        'static unsigned\ngpu_interactive_tick(uint64_t now)', 'static void\ngpu_gov_tick(uint64_t dt, unsigned display_floor)'))
    src = tmp / 'wait.c'
    src.write_text(code.replace('// DECLARATIONS', decl).replace('// INIT', init).replace('// FUNCTIONS', funcs))
    gate = tmp / 'gate.cpp'
    gate.write_text(r'''
#include <cstdint>
#include <cstdlib>
extern "C" void sweet_gpu_display_wait(uint32_t);
extern "C" bool sweet_gpu_fence_passed(uint32_t);
static int sweet_gpu_display_status(uint32_t, uint32_t) { std::abort(); }
static uint32_t sweet_gpu_display_epoch() { std::abort(); }
constexpr uint64_t NSEC_PER_MSEC=1000000;
static void nanoseconds_to_absolutetime(uint64_t n, uint64_t *out) { *out=n; }
struct AppleCLCD {
    uint32_t fPendFence; uint64_t fPendAbs; bool fScanout, fPendHinted;
    struct { unsigned gpuHoldTimeouts, gpuDrops, gpuHolds, gpuLateHolds, gpuSlowReady; } fSt;
    uint32_t fPendEpoch = 0;
    void *fPendHold[4] = {};
    bool syncScanout() const { return false; } // legacy governor fixture; sync path in test-fb-deadlines
    int gpuGateOpen(uint64_t);
};
extern "C" int gate(unsigned fence, unsigned us, bool scanout, bool fresh) {
    static AppleCLCD fb{};
    if (fresh) fb={fence, 1000, scanout, false, {}};
    return fb.gpuGateOpen(1000+1000ull*us);
}
''' + method(fb, 'int\nAppleCLCD::gpuGateOpen(uint64_t now)'))
    obj, binary = tmp / 'wait.o', tmp / 'wait'
    subprocess.run([compiler, '-x', 'c', '-std=gnu11', *flags[1:], '-c', str(src), '-o', str(obj)], check=True)
    subprocess.run([compiler, *flags, str(gate), str(obj), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)
    print('PASS A640 post-idle burst, display demand, PM fence recheck, coalescing, caps, sleep, rollback and downclock')


def build_copy_replay(upstream, tmp):
    # Only upstream local crates. Keep the checkout read-only and avoid a Cargo registry fetch.
    rustc = [os.environ.get('RUSTC', 'rustc'), '--edition=2024', '-L', str(tmp)]
    for name, directory in [('native_metal_schema', 'schema/rust'), ('metal_plan', 'rust/metal-plan'),
                            ('backend_xnu_adreno', 'rust/backend-xnu-adreno')]:
        lib = tmp / f'lib{name}.rlib'
        subprocess.run([*rustc, '--crate-type=rlib', '--crate-name=' + name,
                        upstream / directory / 'src/lib.rs', '-o', lib], check=True)
        rustc.extend(['--extern', name + '=' + str(lib)])
    archive = tmp / 'liba640_copy_replay.a'
    subprocess.run([*rustc, '--crate-type=staticlib', Path(__file__).with_name('a640-copy-plan.rs'),
                    '-o', archive], check=True)
    return archive


def native_bo_test(tmp, cpp, gpu, fb, compiler, flags, repo, upstream):
    # Replay the ring producer as well as its caller. Replace ARM barriers only on the host.
    ring = gpu[gpu.index('#define CP_GPU_VA '):gpu.index('static vm_offset_t cp_memory;')]
    ring += gpu[gpu.index('static struct {', gpu.index('#define PTP_PAGES ')):gpu.index('static bool a630_kept;')]
    (tmp / 'sweet-ring.inc').write_text(ring)
    code = [gpu[gpu.index('#define GVM_BASE '):gpu.index('#define PTP_TABLE ')],
            gpu[gpu.index('static struct {\n\tuint64_t start, size;'):gpu.index('extern void SweetAdrenoPublish(')],
            cpp[cpp.index('#define GEM_MAX '):cpp.index('class SweetAdreno630 :')],
            method(cpp, 'class SweetAdrenoUserClient : public IOUserClient') + ';']
    code.append(next(line for line in gpu.splitlines() if line.startswith('const uint64_t sweet_gpu_uche_trap_base =')))
    for fn in ('uint64_t\nsweet_gpu_fence_ticket(', 'static void\ngpu_next_fence(',
               'bool\nsweet_gpu_ready(', 'bool\nsweet_gpu_param(', 'bool\nsweet_gpu_iova_alloc(',
               'bool\nsweet_gpu_iova_reserve(', 'void\nsweet_gpu_iova_free(',
               'static bool\ngvm_tlb_flush(', 'bool\nsweet_gpu_vm_flush(', 'bool\nsweet_gpu_vm_unmap('):
        code.append(method(gpu, fn))
    for fn in ('static uint32_t\npm4_parity(', 'static uint32_t\npkt7(', 'static void\nring_emit(',
               'static void\nring_flush(', 'static void\nring_time(', 'uint32_t\nsweet_gpu_fence_last(',
               'uint32_t\nsweet_gpu_fence_snapshot(', 'bool\nsweet_gpu_fence_done(', 'bool\nsweet_gpu_fence_passed(', 'bool\nsweet_gpu_check_fault(',
               'void\nsweet_gpu_mark_lost(', 'static uint32_t\ngpu_submit_ibs(', 'uint32_t\nsweet_gpu_submit('):
        code.append(method(gpu, fn).replace('__asm__ volatile ("dsb sy" ::: "memory");', '')
                                   .replace('__asm__ volatile ("dmb oshld" ::: "memory");', ''))
    blit = gpu[gpu.index('#define A6XX_RB_2D_BLIT_CNTL '):gpu.index('/*\n * Stage 8 keep-up:')]
    code.append(blit.replace('__asm__ volatile ("dsb sy" ::: "memory");', ''))
    (tmp / 'sweet-scan.inc').write_text(method(fb, 'bool\nAppleCLCD::scanoutPresent(') + '\n' +
                                        method(fb, 'void\nAppleCLCD::scanBlitPoll(') + '\n' +
                                        method(fb, 'bool\nAppleCLCD::scanCopyPresent('))
    publish = method(cpp, 'extern "C" void\nSweetAdrenoPublish(')
    assert 'native_reclaim_init();' in publish
    pace = publish[publish.index('int paced = 1;'):publish.index('svc->setProperty("SweetGPUChipID"')]
    code.append('static void configurePacing(uint64_t chip) {\n' + pace + '\n}')
    for fn in ('static bool\nnative_ticket_done(', 'static void\nnative_schedule_reclaim(',
               'static void\nnative_append_reclaim(', 'static void\nnative_defer(',
               'static void\nnative_reclaim(', 'static void\nnative_reclaim_init(',
               'bool\nSweetAdrenoUserClient::initWithTask(', 'void\nSweetAdrenoUserClient::free()',
               'IOReturn\nSweetAdrenoUserClient::clientClose(', 'struct sweet_gem *\nSweetAdrenoUserClient::gem(',
               'struct sweet_gem *\nSweetAdrenoUserClient::nativeGem(', 'IOReturn\nSweetAdrenoUserClient::clientMemoryForType(',
               'void\nSweetAdrenoUserClient::releaseGem(', 'IOReturn\nSweetAdrenoUserClient::mapGem(',
               'IOReturn\nSweetAdrenoUserClient::gemNew(', 'IOReturn\nSweetAdrenoUserClient::gemInfo(',
               'static IOReturn\nadreno_out(', 'IOReturn\nSweetAdrenoUserClient::nativeV2Queue(',
               'bool\nSweetAdrenoUserClient::waitFence(',
               'bool\nSweetAdrenoUserClient::nativeBusy(',
               'IOReturn\nSweetAdrenoUserClient::nativeWait(', 'IOReturn\nSweetAdrenoUserClient::nativeSubmit(',
               'IOReturn\nSweetAdrenoUserClient::nativeV2Cpu(', 'IOReturn\nSweetAdrenoUserClient::nativeV2Bo(',
               'IOReturn\nSweetAdrenoUserClient::externalMethod('):
        code.append(method(cpp, fn).replace('__asm__ volatile ("dsb sy" ::: "memory");', ''))
    (tmp / 'sweet-bo.inc').write_text('\n'.join(code))
    binary = tmp / 'native-bo'
    test = Path(__file__).with_name('test-native-adreno-bo.cpp')
    build = [compiler, *flags, '-I' + str(tmp), '-I' + str(repo / 'xnu/gpu-abi')]
    libs = []
    if upstream:
        libs = [build_copy_replay(upstream, tmp), '-lpthread', '-ldl', '-lm']
        backend = repo / 'native-metal/a640'
        consumer = tmp / 'a640-check.o'
        subprocess.run([compiler, *flags, '-x', 'c', '-std=c11', '-DA640_HOST_REPLAY', '-c',
                        backend / 'check.c', '-o', consumer], check=True)
        mesa = upstream / 'cpp/pm4-a740/third_party/mesa-registers/generated'
        build.extend(['-std=c++20', '-DRAPHAEL_NM_A640', '-I' + str(backend),
                      '-I' + str(upstream / 'schema/include'), '-isystem', str(mesa), backend / 'copy.cpp', consumer])
    subprocess.run([*build, str(test), *libs, '-o', str(binary)], check=True)
    subprocess.run([str(binary)], cwd=tmp, check=True, timeout=20)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--compiler', default=os.environ.get('CXX', 'c++'))
    ap.add_argument('--sanitize', action='store_true')
    ap.add_argument('--native-metal', type=Path, help='also compile the upstream Rust planner and A640 copy/clear backend')
    args = ap.parse_args()
    repo = Path(__file__).resolve().parents[2]
    checker = runpy.run_path(str(repo / 'tools/raphael/check-patch-series.py'))
    selected = {GPU, FB, 'bsd/dev/sweet_a630.c', 'bsd/dev/sweet_cpufreq.c', 'bsd/dev/sweet_fb.c', 'bsd/sys/sweet_fb_stats.h',
                'iokit/Kernel/arm/SweetAdrenoABI.h',
                *('iokit/Kernel/arm/' + n for n in HEADERS)}
    with tempfile.TemporaryDirectory(prefix='raphael-official-binding-') as td:
        tmp = Path(td)
        subprocess.run(['git', 'init', '--quiet', str(tmp)], check=True)
        replay_args = argparse.Namespace(patch_dir=repo / 'xnu/patches-11215', through=None, check_hunks_only=False)
        with redirect_stdout(io.StringIO()):
            status = checker['replay'](replay_args, selected, tmp)
        if status:
            return status
        cpp = (tmp / GPU).read_text()
        fb = (tmp / FB).read_text()
        body = method(cpp, 'struct sweet_gem *\nSweetAdrenoUserClient::surfaceGem(SweetSurface *surface)')
        latch = method(fb, 'void\nAppleCLCD::latchWatch(void)')
        # Existing constant-time handle lookup and the fence/alias teardown stay present.
        assert 'return &fGems[handle - 1];' in cpp
        release = method(cpp, 'void\nSweetAdrenoUserClient::releaseGem(struct sweet_gem *g)')
        assert release.index('fSurfaceIndex.erase(') < release.index('waitFence(')
        assert 'sweetfb_officiallatch' in fb and 'const int gate = fb->gpuGateOpen' in fb
        include = tmp / 'iokit/Kernel/arm'
        shim = tmp / 'host-shim'
        (shim / 'IOKit').mkdir(parents=True)
        (shim / 'IOKit/IOLib.h').write_text(SHIM)
        test = tmp / 'bindings.cpp'
        official, pacing, failure = initialization(fb)
        phase = method(fb, 'void\nAppleCLCD::notePhase(uint64_t obs)').replace(
            'AppleCLCD::notePhase(', 'AppleCLCD::productionNotePhase(', 1)
        swap_wait = method(fb, 'IOReturn\nAppleCLCD::swapWaitInner(uint32_t id)')
        test.write_text(HARNESS.replace('// SURFACE_METHOD', body).replace('// LATCH_METHOD', latch)
                        .replace('// OFFICIAL_INIT', official).replace('// PACING_INIT', pacing)
                        .replace('// TIMER_FAILURE', failure)
                        .replace('// PHASE_METHOD', phase).replace('// SWAPWAIT_METHOD', swap_wait))
        flags = ['-std=c++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-I' + str(shim), '-I' + str(include)]
        if args.sanitize:
            flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        binary = tmp / 'bindings'
        subprocess.run([args.compiler, *flags, str(test), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=30)
        stats_test(tmp, fb, (tmp / 'bsd/dev/sweet_fb.c').read_text(), args.compiler, args.sanitize)
        cpu_steering_test(tmp, (tmp / 'bsd/dev/sweet_cpufreq.c').read_text(), args.compiler, flags)
        gpu = (tmp / 'bsd/dev/sweet_a630.c').read_text()
        native_bo_test(tmp, cpp, gpu, fb, args.compiler, flags, repo, args.native_metal)
        display_wait_test(tmp, fb, gpu, args.compiler, flags)
        return 0


if __name__ == '__main__':
    raise SystemExit(main())

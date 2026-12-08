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
    bool fWatching = false, fOfficialLatch = false, fVsyncAlign = false;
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
    for (int early : {0, 1}) for (int scanout : {0, 1})
    for (int ss : {-1, 0, 1}) for (int va : {-1, 0, 1})
    for (int official : {-1, 0, 1}) for (int depth : {-1, 0, 1, 2}) {
        boot_args.clear();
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
        assert(fb.fVsyncAlign == expected_align);
        assert(fb.fOfficialLatch == (official != 0));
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
        assert(!fb.fEarly && !fb.fVsyncAlign && fb.fSwapTimer == nullptr);
        const uint64_t failed_at = clock_now;
        assert(fb.swapWaitInner(9) == kIOReturnSuccess && clock_now == failed_at);
        assert(unexpected_calls == 0 && fb.fSt.swapWaits == 0);
        ++cases;
    }
    assert(cases == 432);
    std::puts("PASS actual pacing initialization: 432 argument combinations, phase gates, immediate SwapWait preserved");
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
    assert len(conversions) == 73 and sum(kind == 's' for kind in conversions) == 3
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


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--compiler', default=os.environ.get('CXX', 'c++'))
    ap.add_argument('--sanitize', action='store_true')
    args = ap.parse_args()
    repo = Path(__file__).resolve().parents[2]
    checker = runpy.run_path(str(repo / 'tools/raphael/check-patch-series.py'))
    selected = {GPU, FB, 'bsd/dev/sweet_fb.c', 'bsd/sys/sweet_fb_stats.h',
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
        return 0


if __name__ == '__main__':
    raise SystemExit(main())

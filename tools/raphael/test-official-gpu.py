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
constexpr uint64_t NSEC_PER_USEC = 1000;
constexpr uintptr_t SWEET_MDP_CTL0 = 0, SWEET_MDP_CTL_FLUSH = 0;
static uint64_t mach_absolute_time() { return clock_now; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = ns; }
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
    bool fWatching = false, fOfficialLatch = true, fVsyncAlign = true;
    bool fLatchCoarseWake = false;
    uint64_t fOfficialLatchAnchor = 0, phase = 0;
    unsigned phase_calls = 0;
    Timer timer;
    Timer *fSwapTimer = &timer;
    void notePhase(uint64_t when) { phase = when; ++phase_calls; }
    void latchWatch();
};
// LATCH_METHOD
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
static void latch_tests() {
    AppleCLCD fb;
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
int main() { surface_tests(); latch_tests(); }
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


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--compiler', default=os.environ.get('CXX', 'c++'))
    ap.add_argument('--sanitize', action='store_true')
    args = ap.parse_args()
    repo = Path(__file__).resolve().parents[2]
    checker = runpy.run_path(str(repo / 'tools/raphael/check-patch-series.py'))
    selected = {GPU, FB, *('iokit/Kernel/arm/' + n for n in HEADERS)}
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
        test.write_text(HARNESS.replace('// SURFACE_METHOD', body).replace('// LATCH_METHOD', latch))
        flags = ['-std=c++17', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-I' + str(shim), '-I' + str(include)]
        if args.sanitize:
            flags += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        binary = tmp / 'bindings'
        subprocess.run([args.compiler, *flags, str(test), '-o', str(binary)], check=True)
        return subprocess.run([str(binary)], timeout=30).returncode


if __name__ == '__main__':
    raise SystemExit(main())

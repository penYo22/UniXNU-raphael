# Raphael display follow-up — 2026-12-08

Patch 0304 lets the existing hardware latch observer run in nonblocking GPU scanout mode, and gives the statistics formatter and sysctl cache a shared 2048-byte text capacity. It has been validated with local patch replay and host tests. No SDK kernel compilation, deployment, reboot, or physical FPS validation of 0304 has been performed by this change's author.

## Why activation was missing

The candidate `619f757c3f685045dfa58ab105a75ff71cfcf102` contains patch 0303's surface index and coarse/fine latch scheduler. In scanout mode, 0271 intentionally defaults `sweetfb_swapsync` to 0, so SwapWait returns immediately. The old assignment `fVsyncAlign = fSwapSync && va != 0` also disabled phase observation and 0303's scheduler, including when `sweetfb_vsyncalign=1` was requested.

[0304](<E:/DSH/unixnu/work/raphael-display-gnss-20261208/xnu/patches-11215/0304-raphael-scanout-latch-activation.patch>) keeps the immediate SwapWait behavior and uses:

```cpp
fSwapSync = fEarly && ss != 0;
fVsyncAlign = fEarly && (fSwapSync || fScanout) && va != 0;
```

Only early scanout is newly allowed to align independently of synchronous SwapWait. The old low-pool and copy-path prerequisites remain. `sweetfb_vsyncalign=0` disables alignment; `sweetfb_officiallatch=0` selects the legacy 500-us poll. Failure to allocate/register the early swap timer now clears alignment as well as `fEarly`, preserving the free-running vsync fallback.

The existing observer still requires a real nonzero flush mask observed busy before its busy-to-clear completion. No-flush calls do not establish a phase. A coarse wake that overshoots completion clears the official anchor without teaching the phase; fine observations reacquire it. The patch adds no blocking work in latchWatch or notePhase and leaves the GPU waits, retire/hold logic and both timer deadlines otherwise unchanged. All latchWatch calls remain on the display work loop: before pending-swap handling and after a successful early presentation. The independent caller-side phase observation in synchronous SwapWait remains behind `fSwapSync`.

## Statistics capacity

Both the producer and BSD sysctl cache now take their limit from private `bsd/sys/sweet_fb_stats.h`:

```c
#define SWEET_FB_STATS_TEXT_MAX 2048
```

The header is introduced by the patch. Both translation units include that same source file with paths relative to their source directories, avoiding a new public header export. The recorded Apple framebuffer compile command searches `EXPORT_HDRS/bsd`, not arbitrary newly added private headers in the BSD source directory; the explicit source-relative include resolves without build-system changes. The host test compiles real C and C++ files in those original directory locations and checks both includes resolve to the same header.

No v1 fields, names or value semantics change. The exact current formatter has 73 conversions. With every unsigned integer at its type maximum, every signed conversion at `INT_MIN` and the longest currently possible mode strings, it needs **1857 bytes including NUL**. This deliberately conservative fixture passes through the actual C publisher and sysctl handler without truncation. It exceeds the old 1024-byte capacity. This is a capacity check, not a claim that the observed short-running device response was truncated. Missing fields must still fail collection; they must never be replaced with zeros.

## Verification

The expanded [test entry point](<E:/DSH/unixnu/work/raphael-display-gnss-20261208/tools/raphael/test-official-gpu.py>) replays the actual patch series and extracts the production initialization, latchWatch, notePhase, SwapWait, statistic format, publisher and sysctl handler. In particular, alignment starts false in the fixture and is set by the real argument parser block, rather than being hard-coded true.

Tests passed with Ubuntu Clang **21.1.8**, ASan + UBSan, and GCC **15.2.0**:

- 432 initialization combinations over early/scanout prerequisites, missing/0/1 swapsync and vsyncalign, missing/0/1 officiallatch, and missing/0/1/2 swap depth. The scanout defaults enable observation while SwapWait stays immediate. Every combination also exercises the actual swap-timer failure fallback.
- Real hardware-bit observer behavior: no false phase without a busy flush, fine and coarse handoff, coarse overshoot recovery, and both explicit rollback modes. The real notePhase implementation is invoked through a counting wrapper.
- Existing surfaceGem allocation failure, stale-hit, 24000 linear-oracle operations, and 4096-slot reuse checks.
- Real statistics formatter/publisher/sysctl round trip at the 1857-byte upper fixture, three cache swaps, unchanged final scanout field, shared-header include topology, and untouched buffer sentinels.

The existing [framebuffer regression suite](<E:/DSH/unixnu/work/raphael-display-gnss-20261208/tools/raphael/test-fb-deadlines.py>) also passed with Clang: seven CPU fallback scenarios, empty-swap retention, consume-expired-once behavior, successor presentation, anchored refresh deadlines, overrun skipping, phase loss and repeated dispatch lateness.

Commands from PowerShell:

```powershell
wsl.exe -d Ubuntu -u root -- env PYTHONDONTWRITEBYTECODE=1 python3 -B /mnt/e/DSH/unixnu/work/raphael-display-gnss-20261208/tools/raphael/test-official-gpu.py --compiler clang++ --sanitize
wsl.exe -d Ubuntu -u root -- env PYTHONDONTWRITEBYTECODE=1 python3 -B /mnt/e/DSH/unixnu/work/raphael-display-gnss-20261208/tools/raphael/test-official-gpu.py --compiler g++
wsl.exe -d Ubuntu -u root -- env PYTHONDONTWRITEBYTECODE=1 CXX=clang++ python3 -B /mnt/e/DSH/unixnu/work/raphael-display-gnss-20261208/tools/raphael/test-fb-deadlines.py
```

## What the current device evidence does and does not explain

The already saved [candidate diagnostic response](<E:/DSH/unixnu/outputs/device-diagnostics/live-raphael-20261208/20261208T151839653378Z-diagnostics/2-ssh-diagnostics.stdout:6>) has a complete statistics line: timer `vsync_s=59.98`, `swaps_s=9.99`, `swapsync=0`, `scanout_us=663.90`, `scanout_us_max=749`. Its trace shows approximately 100-ms swap arrivals, scan programming about 0.7–1.0 ms after arrival, and much later caller-side SwapWait calls that complete immediately. This supports investigating producer/compositor cadence; it does not show the existing 16-ms maximum GPU drain as the active bottleneck in that window. No controlled continuous-input scene is bound to this response, so its roughly 10 swaps/s alone is not a dynamic performance ceiling.

0304 repairs a demonstrated inactive path; it does not establish why the compositor generated those 100-ms swaps or guarantee 60 unique display updates. Runtime compositor enablement, driver loading and a continuous common scene still need independent verification. The synchronous post-swap GPU drain remains unchanged because the current measured submission time does not establish it as a hotspot.

Timer `hz` uses integer `1000000 / 16667`, so a value of 59 accompanies the nominal 60-Hz schedule. `scanout_frames` counts submissions; `scanout_latched` counts software-observed flush retirements. Neither these rates nor the timer count is physical panel FPS. The trace ring's relative snapshots cannot be stitched into a complete absolute timeline or whole-window frame percentiles. Physical presentation claims still require independent presentation evidence.

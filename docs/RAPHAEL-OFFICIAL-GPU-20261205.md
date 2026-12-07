# Official UniXNU GPU helpers on Raphael (2026-12-05)

This branch adapts two official components to the existing A640/iOS 18 driver. It preserves the captured working baseline at `054b31f3eb65ebb7fb0956a2a7866e567f718822` and adds patch 0303 after the existing deadline and expired-swap fixes. The [2026-12-07 upstream review](RAPHAEL-OFFICIAL-GPU-20261207.md) records the newer A740 pin, its prerequisites, and the traceable kernel-build workflow.

## Pinned sources and scope

- UniXNU framework: `f383c9fad229bee0e9b2161fd05c6eaf78bc858e`.
- [Adreno740](https://github.com/UniXNU/Adreno740/commit/a8a41de8c65c903887083ad7e02ef2b69ab8cbde): exact `NativeAdrenoHandleIndex.h`, MIT license. The index accelerates the remaining retained-IOSurface-to-BO lookup. The existing constant-time numeric GEM-handle lookup stays intact. Hits are validated against live storage; missing entries and allocation failure use the original linear lookup; teardown erases the surface identity before releasing it.
- [GopFramebuffer](https://github.com/UniXNU/GopFramebuffer/commit/2bb3503f0d6206a14011abe5104448e82700f19d): exact `NativeLatchSchedule.h`, BSD-2-Clause-Patent license. The existing MDP flush watcher uses an optional initial coarse sleep followed by 150-us polls. A coarse wake that misses the edge resets the new anchor and does not train the display phase. Fine observations retain midpoint correction. `sweetfb_officiallatch=0` selects the legacy 500-us polling path.

Full license notices are emitted into `iokit/Kernel/arm/OfficialGpuLicenses.txt` by the patch. The A640/GMUv2/SMMU programming, GPU ABI, BO cache rules, explicit synchronization, surface holds, and expired-swap handling retain their existing implementations.

The official AdrenoMetal revision `bfb49d4e7230e03898a51dea0d51c2ba79e69645` was inspected. Its Metal frontend, command-buffer monitor fix, worker-policy propagation, metal2vulkan, and A740-specific driver interfaces are separate integration work. They are not included in this patch. This is a component backport onto XNU 11215, not a replacement with the official XNU 12377/sheng platform.

## Verification completed before the candidate kernel build

- Actual patch-series replay and production `surfaceGem` / `latchWatch` method bodies compiled with Clang ASan/UBSan and GCC under strict C++17 warnings.
- Surface allocation failures, stale entries, slot reuse, 24,000 deterministic operations against a linear oracle, and 4,096-slot fallback passed.
- Hardware flush gating, fine/coarse handoff, overshoot recovery, and the legacy boot switch passed in the production-method harness.
- Existing CPU fallback/empty-swap retention, refresh deadline, and expired-swap successor regressions passed.
- The official latch helper's original host tests passed under ASan/UBSan, including overflow and phase recovery.

These are host control-flow checks. A complete Apple kernel compilation and real hardware observations must be recorded separately with the exact source and image hashes. The original kernel, Safari no-JIT, Wi-Fi, and LOC source checkouts have not been modified by this branch.

## Frame-rate comparison still required

Use the same device, scene, animation/input sequence, refresh setting, thermal state, and capture duration for baseline and candidate. Preserve raw per-window statistics and trace records. Report producer submissions, software-observed scanout completion/retirement, timeout/drop counts, and frame-time percentiles separately. Deduplicate trace IDs and reject partial or overwritten trace windows.

A periodic vsync counter near 60 Hz is a timer observation. `scanout_latched` is a software-observed retirement counter and does not by itself prove 60 unique panel refreshes per second. Use external high-frame-rate capture or another independent presentation signal where available. No FPS improvement is claimed before such measurements.

Retain the baseline image and its hashes. The latch boot switch allows a legacy scheduling control but does not disable the surface index, so it cannot replace a complete baseline/candidate comparison. Any temporary boot requires applicable fresh authorization; this source change does not authorize flash, erase, or an automatic reboot.
